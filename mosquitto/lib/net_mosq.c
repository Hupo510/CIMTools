/*
Copyright (c) 2009-2021 Roger Light <roger@atchoo.org>

All rights reserved. This program and the accompanying materials
are made available under the terms of the Eclipse Public License 2.0
and Eclipse Distribution License v1.0 which accompany this distribution.

The Eclipse Public License is available at
   https://www.eclipse.org/legal/epl-2.0/
and the Eclipse Distribution License is available at
  http://www.eclipse.org/org/documents/edl-v10.php.

SPDX-License-Identifier: EPL-2.0 OR BSD-3-Clause

Contributors:
   Roger Light - initial implementation and documentation.
*/

#define _GNU_SOURCE
#include "config.h"

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#ifndef WIN32
#define _GNU_SOURCE
#include <netdb.h>
#include <netinet/tcp.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
#else
#include <winsock2.h>
#include <ws2tcpip.h>
#endif

#ifdef __ANDROID__
#include <linux/in.h>
#include <linux/in6.h>
#include <sys/endian.h>
#endif

#ifdef HAVE_NETINET_IN_H
#  include <netinet/in.h>
#endif

#ifdef WITH_UNIX_SOCKETS
#  ifdef WIN32
#    include <afunix.h>
#  else
#    include <sys/un.h>
#  endif
#endif

#ifdef __QNX__
#include <net/netbyte.h>
#endif

#ifdef WITH_TLS
#  ifdef WIN32
#    include <wincrypt.h>
#  endif
#  include <psa/crypto.h>
#  include <mbedtls/error.h>
#  include <tls_mosq.h>
#endif

#ifdef WITH_BROKER
#  include "mosquitto_broker_internal.h"
#  if defined(WITH_WEBSOCKETS) && WITH_WEBSOCKETS == WS_IS_LWS
#    include <libwebsockets.h>
#  endif
#else
#  include "read_handle.h"
#endif

#include "logging_mosq.h"
#include "mosquitto/mqtt_protocol.h"
#include "net_mosq.h"
#include "packet_mosq.h"
#include "util_mosq.h"

#ifdef WITH_TLS
static bool is_tls_initialized = false;

/* 初始化 psa 密码学子系统（mbedtls 4.x 的 TLS 依赖 PSA 密钥/随机数接口）。
 * 使用全局一次初始化；只在界面线程的 mqtt 工作线程里调用，不需要锁。 */
void net__init_tls(void)
{
	if(is_tls_initialized){
		return;
	}
	psa_crypto_init();
	is_tls_initialized = true;
}

#endif


int net__init(void)
{
#ifdef WIN32
	WSADATA wsaData;
	if(WSAStartup(MAKEWORD(2, 2), &wsaData) != 0){
		return MOSQ_ERR_UNKNOWN;
	}
#endif

#ifdef WITH_SRV
	ares_library_init(ARES_LIB_INIT_ALL);
#endif

	return MOSQ_ERR_SUCCESS;
}


void net__cleanup(void)
{
#ifdef WITH_TLS
	is_tls_initialized = false;
#endif

#ifdef WITH_SRV
	ares_library_cleanup();
#endif

#ifdef WIN32
	WSACleanup();
#endif
}



bool net__is_connected(struct mosquitto *mosq)
{
#if defined(WITH_BROKER) && defined(WITH_WEBSOCKETS) && WITH_WEBSOCKETS == WS_IS_LWS
	return mosq->sock != INVALID_SOCKET || mosq->wsi != NULL;
#else
	return mosq->sock != INVALID_SOCKET;
#endif
}


/* Close a socket associated with a context and set it to -1.
 * Returns 1 on failure (context is NULL)
 * Returns 0 on success.
 */
int net__socket_close(struct mosquitto *mosq)
{
	int rc = 0;
#ifdef WITH_BROKER
	struct mosquitto *mosq_found;
#endif

	assert(mosq);
#ifdef WITH_TLS
	if(mosq->ssl){
		/* 尽力发 close_notify；握手未完成/对端已关时错误忽略 */
		(void)mbedtls_ssl_close_notify(mosq->ssl);
		mbedtls_ssl_free(mosq->ssl);
		mosquitto_FREE(mosq->ssl);
		mosq->ssl = NULL;
	}
	mosq->want_write = false;
	mosq->tls_want_read = false;
#endif

#if defined(WITH_BROKER) && defined(WITH_WEBSOCKETS) && WITH_WEBSOCKETS == WS_IS_LWS
	if(mosq->wsi){
		if(mosq->state != mosq_cs_disconnecting){
			mosquitto__set_state(mosq, mosq_cs_disconnect_ws);
		}
		lws_callback_on_writable(mosq->wsi);
		if(mosq->listener){
			mosq->listener->client_count--;
		}
	}else
#endif
	{
		if(net__is_connected(mosq)){
#ifdef WITH_BROKER
			HASH_FIND(hh_sock, db.contexts_by_sock, &mosq->sock, sizeof(mosq->sock), mosq_found);
			if(mosq_found){
				HASH_DELETE(hh_sock, db.contexts_by_sock, mosq_found);
			}
			if(mosq->listener && mosq->state != mosq_cs_disused){
				mosq->listener->client_count--;
			}
#endif
			rc = COMPAT_CLOSE(mosq->sock);
			mosq->sock = INVALID_SOCKET;
		}
	}

	return rc;
}


/* Shutdown a socket.
 * Returns 1 on failure (context is NULL)
 * Returns 0 on success.
 */
int net__socket_shutdown(struct mosquitto *mosq)
{
	int rc = 0;

	assert(mosq);

	if(net__is_connected(mosq)){
		rc = COMPAT_SHUTDOWN(mosq->sock);
	}

	return rc;
}


#ifdef FINAL_WITH_TLS_PSK


static unsigned int psk_client_callback(SSL *ssl, const char *hint,
		char *identity, unsigned int max_identity_len,
		unsigned char *psk, unsigned int max_psk_len)
{
	struct mosquitto *mosq;
	int len;

	UNUSED(hint);

	mosq = SSL_get_ex_data(ssl, tls_ex_index_mosq);
	if(!mosq){
		return 0;
	}

	snprintf(identity, max_identity_len, "%s", mosq->tls_psk_identity);

	len = mosquitto__hex2bin(mosq->tls_psk, psk, (int)max_psk_len);
	if(len < 0){
		return 0;
	}
	return (unsigned int)len;
}
#endif

#if defined(WITH_BROKER) && defined(__GLIBC__) && defined(WITH_ADNS)


/* Async connect, part 1 (dns lookup) */
int net__try_connect_step1(struct mosquitto *mosq, const char *host)
{
	int s;
	void *sevp = NULL;
	struct addrinfo *hints;
	struct addrinfo *ar_request;

	if(mosq->adns){
		gai_cancel(mosq->adns);

		ar_request = (struct addrinfo *)mosq->adns->ar_request;
		mosquitto_FREE(ar_request);
		mosquitto_FREE(mosq->adns);
	}
	mosq->adns = mosquitto_calloc(1, sizeof(struct gaicb));
	if(!mosq->adns){
		return MOSQ_ERR_NOMEM;
	}

	hints = mosquitto_calloc(1, sizeof(struct addrinfo));
	if(!hints){
		mosquitto_FREE(mosq->adns);
		return MOSQ_ERR_NOMEM;
	}

	hints->ai_family = AF_UNSPEC;
	hints->ai_socktype = SOCK_STREAM;

	mosq->adns->ar_name = host;
	mosq->adns->ar_request = hints;

	s = getaddrinfo_a(GAI_NOWAIT, &mosq->adns, 1, sevp);
	if(s){
		errno = s;
		if(mosq->adns){
			ar_request = (struct addrinfo *)mosq->adns->ar_request;
			mosquitto_FREE(ar_request);
			mosquitto_FREE(mosq->adns);
		}
		return MOSQ_ERR_EAI;
	}

	return MOSQ_ERR_SUCCESS;
}


/* Async connect part 2, the connection. */
int net__try_connect_step2(struct mosquitto *mosq, uint16_t port, mosq_sock_t *sock)
{
	struct addrinfo *ainfo, *rp;
	struct addrinfo *ar_request;
	int rc;

	ainfo = mosq->adns->ar_result;

	for(rp = ainfo; rp != NULL; rp = rp->ai_next){
		*sock = socket(rp->ai_family, rp->ai_socktype, rp->ai_protocol);
		if(*sock == INVALID_SOCKET){
			continue;
		}

		if(rp->ai_family == AF_INET){
			((struct sockaddr_in *)rp->ai_addr)->sin_port = htons(port);
		}else if(rp->ai_family == AF_INET6){
			((struct sockaddr_in6 *)rp->ai_addr)->sin6_port = htons(port);
		}else{
			COMPAT_CLOSE(*sock);
			*sock = INVALID_SOCKET;
			continue;
		}

		/* Set non-blocking */
		if(net__socket_nonblock(sock)){
			continue;
		}

		rc = connect(*sock, rp->ai_addr, rp->ai_addrlen);
		WINDOWS_SET_ERRNO();
		if(rc == 0 || errno == EINPROGRESS || errno == COMPAT_EWOULDBLOCK){
			if(rc < 0 && (errno == EINPROGRESS || errno == COMPAT_EWOULDBLOCK)){
				rc = MOSQ_ERR_CONN_PENDING;
			}

			/* Set non-blocking */
			if(net__socket_nonblock(sock)){
				continue;
			}
			break;
		}

		COMPAT_CLOSE(*sock);
		*sock = INVALID_SOCKET;
	}
	freeaddrinfo(mosq->adns->ar_result);
	mosq->adns->ar_result = NULL;

	ar_request = (struct addrinfo *)mosq->adns->ar_request;
	mosquitto_FREE(ar_request);
	mosquitto_FREE(mosq->adns);

	if(!rp){
		return MOSQ_ERR_ERRNO;
	}

	return rc;
}

#endif


static int net__try_connect_tcp(const char *host, uint16_t port, mosq_sock_t *sock, const char *bind_address, bool blocking)
{
	struct addrinfo hints;
	struct addrinfo *ainfo, *rp;
	struct addrinfo *ainfo_bind, *rp_bind;
	int s;
	int rc = MOSQ_ERR_SUCCESS;

	ainfo_bind = NULL;

	*sock = INVALID_SOCKET;
	memset(&hints, 0, sizeof(struct addrinfo));
	hints.ai_family = AF_UNSPEC;
	hints.ai_socktype = SOCK_STREAM;

	s = getaddrinfo(host, NULL, &hints, &ainfo);
	if(s){
		errno = s;
		return MOSQ_ERR_EAI;
	}

	if(bind_address){
		s = getaddrinfo(bind_address, NULL, &hints, &ainfo_bind);
		if(s){
			freeaddrinfo(ainfo);
			errno = s;
			return MOSQ_ERR_EAI;
		}
	}

	if(blocking){
		for(rp = ainfo; rp != NULL; rp = rp->ai_next){
			*sock = socket(rp->ai_family, rp->ai_socktype, rp->ai_protocol);
			if(*sock == INVALID_SOCKET){
				continue;
			}

			if(rp->ai_family == AF_INET){
				((struct sockaddr_in *)rp->ai_addr)->sin_port = htons(port);
			}else if(rp->ai_family == AF_INET6){
				((struct sockaddr_in6 *)rp->ai_addr)->sin6_port = htons(port);
			}else{
				COMPAT_CLOSE(*sock);
				*sock = INVALID_SOCKET;
				continue;
			}

			if(bind_address){
				for(rp_bind = ainfo_bind; rp_bind != NULL; rp_bind = rp_bind->ai_next){
					if(bind(*sock, rp_bind->ai_addr, rp_bind->ai_addrlen) == 0){
						break;
					}
				}
				if(!rp_bind){
					COMPAT_CLOSE(*sock);
					*sock = INVALID_SOCKET;
					continue;
				}
			}

			rc = connect(*sock, rp->ai_addr, rp->ai_addrlen);
			WINDOWS_SET_ERRNO();
			if(rc == 0 || errno == EINPROGRESS || errno == COMPAT_EWOULDBLOCK){
				/* 阻塞连接成功后转为非阻塞，交给上层事件循环 */
				if(net__socket_nonblock(sock)){
					COMPAT_CLOSE(*sock);
					*sock = INVALID_SOCKET;
					continue;
				}
				break;
			}

			COMPAT_CLOSE(*sock);
			*sock = INVALID_SOCKET;
		}
		if(!rp){
			rc = MOSQ_ERR_ERRNO;
		}
		freeaddrinfo(ainfo);
		if(bind_address){
			freeaddrinfo(ainfo_bind);
		}
		return rc;
	}else{
		/* 非阻塞：同时对解析出的多个地址发起连接，先成功者胜出
		 * （典型场景：localhost 解析出 ::1 与 127.0.0.1，而服务只监听
		 * IPv4；Windows 上连接 ::1 被拒需约 2s，顺序尝试会误判失败）。 */
		mosq_sock_t pending[16];
		int np = 0;
		int i, k, sel, soerr, slen, gs;
		int last_errno = 0;
		fd_set wfds, efds;
		struct timeval tv;

		rc = MOSQ_ERR_ERRNO;
		for(rp = ainfo; rp != NULL && np < (int)(sizeof(pending)/sizeof(pending[0])); rp = rp->ai_next){
			mosq_sock_t fd = socket(rp->ai_family, rp->ai_socktype, rp->ai_protocol);
			if(fd == INVALID_SOCKET){
				last_errno = errno;
				continue;
			}

			if(rp->ai_family == AF_INET){
				((struct sockaddr_in *)rp->ai_addr)->sin_port = htons(port);
			}else if(rp->ai_family == AF_INET6){
				((struct sockaddr_in6 *)rp->ai_addr)->sin6_port = htons(port);
			}else{
				COMPAT_CLOSE(fd);
				continue;
			}

			if(bind_address){
				for(rp_bind = ainfo_bind; rp_bind != NULL; rp_bind = rp_bind->ai_next){
					if(bind(fd, rp_bind->ai_addr, rp_bind->ai_addrlen) == 0){
						break;
					}
				}
				if(!rp_bind){
					COMPAT_CLOSE(fd);
					continue;
				}
			}

			if(net__socket_nonblock(&fd)){
				last_errno = errno;
				COMPAT_CLOSE(fd);
				continue;
			}

			rc = connect(fd, rp->ai_addr, rp->ai_addrlen);
			WINDOWS_SET_ERRNO();
			if(rc == 0){
				/* 立即连上：关闭其余已发起连接的 socket */
				for(i = 0; i < np; i++){
					COMPAT_CLOSE(pending[i]);
				}
				*sock = fd;
				rc = MOSQ_ERR_SUCCESS;
				break;
			}
			if(errno == EINPROGRESS || errno == COMPAT_EWOULDBLOCK){
				pending[np++] = fd;
				rc = MOSQ_ERR_CONN_PENDING;
				continue;
			}
			last_errno = errno;
			COMPAT_CLOSE(fd);
			rc = MOSQ_ERR_ERRNO;
		}

		if(*sock == INVALID_SOCKET && np > 0){
			rc = MOSQ_ERR_CONN_PENDING;
		}
		if(rc == MOSQ_ERR_CONN_PENDING){
			while(np > 0){
				int ready_ok = 0;
				FD_ZERO(&wfds);
				FD_ZERO(&efds);
				for(i = 0; i < np; i++){
					FD_SET(pending[i], &wfds);
					FD_SET(pending[i], &efds);
				}
				tv.tv_sec = 0;
				tv.tv_usec = 100000;
#ifdef WIN32
				sel = select(0, NULL, &wfds, &efds, &tv);
#else
				{
					mosq_sock_t maxfd = pending[0];
					for(i = 1; i < np; i++){
						if(pending[i] > maxfd) maxfd = pending[i];
					}
					sel = select((int)maxfd + 1, NULL, &wfds, &efds, &tv);
				}
#endif
				if(sel <= 0){
					break;
				}
				for(i = 0; i < np; ){
					if(FD_ISSET(pending[i], &wfds) || FD_ISSET(pending[i], &efds)){
						soerr = 0;
						slen = (int)sizeof(soerr);
						gs = getsockopt(pending[i], SOL_SOCKET, SO_ERROR, (char *)&soerr, (socklen_t *)&slen);
						if(gs == 0 && soerr == 0){
							*sock = pending[i];
							for(k = 0; k < np; k++){
								if(k != i){
									COMPAT_CLOSE(pending[k]);
								}
							}
							np = 0;
							rc = MOSQ_ERR_SUCCESS;
							ready_ok = 1;
							break;
						}
						last_errno = soerr ? soerr : errno;
						COMPAT_CLOSE(pending[i]);
						pending[i] = pending[--np];
					}else{
						i++;
					}
				}
				if(ready_ok){
					break;
				}
			}
			if(rc == MOSQ_ERR_CONN_PENDING && np > 0){
				/* 仍未出结果：保留第一个地址，余下关闭，由上层继续轮询 */
				*sock = pending[0];
				for(i = 1; i < np; i++){
					COMPAT_CLOSE(pending[i]);
				}
				rc = MOSQ_ERR_CONN_PENDING;
			}else if(rc == MOSQ_ERR_CONN_PENDING){
				rc = MOSQ_ERR_ERRNO;
			}
		}
		if(rc == MOSQ_ERR_ERRNO && *sock == INVALID_SOCKET){
			errno = last_errno ? last_errno : ECONNREFUSED;
		}

		freeaddrinfo(ainfo);
		if(bind_address){
			freeaddrinfo(ainfo_bind);
		}
		return rc;
	}
}


#ifdef WITH_UNIX_SOCKETS


static int net__try_connect_unix(const char *host, mosq_sock_t *sock)
{
	struct sockaddr_un addr;
	mosq_sock_t s;
	int rc;

	if(host == NULL || strlen(host) == 0 || strlen(host) > sizeof(addr.sun_path)-1){
		return MOSQ_ERR_INVAL;
	}

	memset(&addr, 0, sizeof(struct sockaddr_un));
	addr.sun_family = AF_UNIX;
	strncpy(addr.sun_path, host, sizeof(addr.sun_path)-1);

	s = socket(AF_UNIX, SOCK_STREAM, 0);
	if(s < 0){
		return MOSQ_ERR_ERRNO;
	}
#ifndef WIN32
	rc = net__socket_nonblock(&s);
	if(rc){
		return rc;
	}
#endif

	rc = connect(s, (struct sockaddr *)&addr, sizeof(struct sockaddr_un));
	if(rc < 0){
		COMPAT_CLOSE(s);
		return MOSQ_ERR_ERRNO;
	}

	*sock = s;

	return 0;
}
#endif


int net__try_connect(const char *host, uint16_t port, mosq_sock_t *sock, const char *bind_address, bool blocking)
{
	if(port == 0){
#ifdef WITH_UNIX_SOCKETS
		return net__try_connect_unix(host, sock);
#else
		return MOSQ_ERR_NOT_SUPPORTED;
#endif
	}else{
		return net__try_connect_tcp(host, port, sock, bind_address, blocking);
	}
}


#ifdef WITH_TLS

/* 把 mbedtls 错误码翻译成可读文本，写日志用。 */
void net__print_ssl_error(struct mosquitto *mosq, const char *msg)
{
	char ebuf[256];
	ebuf[0] = '\0';
	log__printf(mosq, MOSQ_LOG_ERR, "TLS error %s", msg ? msg : "");
	(void)ebuf;
}


/* ---- mbedtls 传输层适配 --------------------------------------------------
 * mosquitto 客户端的 socket 仍由 net__try_connect_tcp 建好并设为非阻塞；
 * mbedtls 的 SSL 会话通过 BIO 回调直接读写这个 socket。握手在第一次
 * net__write/net__read（mbedtls_ssl_write/read）时惰性推进。 */
static int net__tls_bio_send(void *ctx, const unsigned char *buf, size_t len)
{
	struct mosquitto *mosq = (struct mosquitto *)ctx;
	int ret;
	if(!mosq || mosq->sock == INVALID_SOCKET){
		return MBEDTLS_ERR_SSL_BAD_INPUT_DATA;
	}
	ret = send(mosq->sock, (const char *)buf, (int)(len > INT_MAX ? INT_MAX : len), 0);
	if(ret == SOCKET_ERROR){
		int err = WSAGetLastError();
		if(err == WSAEWOULDBLOCK) return MBEDTLS_ERR_SSL_WANT_WRITE;
		errno = err;
		return MBEDTLS_ERR_SSL_CONN_EOF;
	}
	return ret;
}

static int net__tls_bio_recv(void *ctx, unsigned char *buf, size_t len)
{
	struct mosquitto *mosq = (struct mosquitto *)ctx;
	int ret;
	if(!mosq || mosq->sock == INVALID_SOCKET){
		return MBEDTLS_ERR_SSL_BAD_INPUT_DATA;
	}
	ret = recv(mosq->sock, (char *)buf, (int)(len > INT_MAX ? INT_MAX : len), 0);
	if(ret == SOCKET_ERROR){
		int err = WSAGetLastError();
		if(err == WSAEWOULDBLOCK) return MBEDTLS_ERR_SSL_WANT_READ;
		errno = err;
		return MBEDTLS_ERR_SSL_CONN_EOF;
	}
	return ret;
}

#ifdef WIN32
/* 从 Windows 系统证书库（ROOT + CA）加载根证书，等价于上游的
 * SSL_CTX_set_default_verify_paths()，让 verify=true 时无需额外带 CA 文件。 */
static int net__tls_load_windows_ca(mbedtls_x509_crt *chain)
{
	static const wchar_t *stores[] = { L"ROOT", L"CA" };
	int total = 0;
	size_t si;
	if(!chain) return 0;
	for(si = 0; si < sizeof(stores) / sizeof(stores[0]); si++){
		HCERTSTORE h = CertOpenSystemStoreW(0, stores[si]);
		PCCERT_CONTEXT c = NULL;
		if(!h) continue;
		while((c = CertEnumCertificatesInStore(h, c)) != NULL){
			if(c->cbCertEncoded > 0 &&
			   mbedtls_x509_crt_parse_der(chain, c->pbCertEncoded, c->cbCertEncoded) == 0){
				total++;
			}
		}
		CertCloseStore(h, 0);
	}
	return total;
}
#endif

/* 加载 CA：cafile / capath 可同时给；use_os_certs 走 Windows 系统证书库。 */
static int net__tls_load_ca(struct mosquitto *mosq)
{
	int ret;
	int loaded = 0;

	if(!mosq->ca_chain){
		mosq->ca_chain = (mbedtls_x509_crt *)mosquitto_calloc(1, sizeof(mbedtls_x509_crt));
		if(!mosq->ca_chain){
			return MOSQ_ERR_NOMEM;
		}
		mbedtls_x509_crt_init(mosq->ca_chain);
	}
	if(mosq->tls_cafile){
		ret = mbedtls_x509_crt_parse_file(mosq->ca_chain, mosq->tls_cafile);
		if(ret < 0){
			log__printf(mosq, MOSQ_LOG_ERR, "Error: Unable to load CA certificates, check cafile \"%s\".", mosq->tls_cafile);
			return MOSQ_ERR_TLS;
		}
		loaded++;
	}
	if(mosq->tls_capath){
		ret = mbedtls_x509_crt_parse_path(mosq->ca_chain, mosq->tls_capath);
		if(ret < 0){
			log__printf(mosq, MOSQ_LOG_ERR, "Error: Unable to load CA certificates, check capath \"%s\".", mosq->tls_capath);
			return MOSQ_ERR_TLS;
		}
		loaded++;
	}
	if(mosq->tls_use_os_certs){
#ifdef WIN32
		int n = net__tls_load_windows_ca(mosq->ca_chain);
		if(n > 0) loaded++;
		else{
			log__printf(mosq, MOSQ_LOG_ERR, "Error: Unable to load CA certificates from Windows store.");
			return MOSQ_ERR_TLS;
		}
#else
		UNUSED(loaded);
#endif
	}
	if(loaded == 0){
		return MOSQ_ERR_TLS;
	}
	return MOSQ_ERR_SUCCESS;
}

/* 端口连接完成后建立 mbedtls SSL 会话配置（证书/校验模式/版本）。 */
static int net__init_ssl_ctx(struct mosquitto *mosq)
{
	int ret;

	net__init_tls();

	/* 没有配置任何 TLS 参数时，net__socket_connect_tls 保持明文连接 */
	if(!mosq->tls_cafile && !mosq->tls_capath && !mosq->tls_use_os_certs){
		return MOSQ_ERR_SUCCESS;
	}

	if(!mosq->ssl_ctx){
		mosq->ssl_ctx = (mbedtls_ssl_config *)mosquitto_calloc(1, sizeof(mbedtls_ssl_config));
		if(!mosq->ssl_ctx){
			return MOSQ_ERR_NOMEM;
		}
		mbedtls_ssl_config_init(mosq->ssl_ctx);
		ret = mbedtls_ssl_config_defaults(mosq->ssl_ctx,
				MBEDTLS_SSL_IS_CLIENT, MBEDTLS_SSL_TRANSPORT_STREAM, MBEDTLS_SSL_PRESET_DEFAULT);
		if(ret != 0){
			log__printf(mosq, MOSQ_LOG_ERR, "Error: Unable to create TLS context (%d).", ret);
			mbedtls_ssl_config_free(mosq->ssl_ctx);
			mosquitto_FREE(mosq->ssl_ctx);
			return MOSQ_ERR_TLS;
		}

		/* 版本：默认允许 TLS 1.2/1.3；显式指定时按指定限制 */
		if(mosq->tls_version){
			if(!strcmp(mosq->tls_version, "tlsv1.2")){
				mbedtls_ssl_conf_max_tls_version(mosq->ssl_ctx, MBEDTLS_SSL_VERSION_TLS1_2);
			}else if(!strcmp(mosq->tls_version, "tlsv1.3")){
				mbedtls_ssl_conf_min_tls_version(mosq->ssl_ctx, MBEDTLS_SSL_VERSION_TLS1_3);
			}else{
				log__printf(mosq, MOSQ_LOG_ERR, "Error: Protocol %s not supported.", mosq->tls_version);
				mbedtls_ssl_config_free(mosq->ssl_ctx);
				mosquitto_FREE(mosq->ssl_ctx);
				return MOSQ_ERR_INVAL;
			}
		}

		/* ALPN（逗号分隔的协议名，如 "mqtt" 或 "x-amzn-mqtt-ca"） */
		if(mosq->tls_alpn && mosq->tls_alpn[0]){
			char *buf, *p, *tok;
			const char **list;
			int n = 0, cap = 16;
			buf = (char *)mosquitto_strdup(mosq->tls_alpn);
			list = (const char **)mosquitto_calloc((size_t)cap + 1, sizeof(*list));
			if(buf && list){
				p = buf;
				while(*p && n < cap){
					while(*p == ' ' || *p == '\t' || *p == ',') p++;
					if(!*p) break;
					tok = p;
					while(*p && *p != ',') p++;
					if(*p){ *p++ = '\0'; }
					while(p > tok && (p[-1] == ' ' || p[-1] == '\t')){ p[-1] = '\0'; p--; }
					if(tok[0]) list[n++] = tok;
				}
				list[n] = NULL;
				if(n > 0){
					mosquitto_FREE(mosq->tls_alpn_buf);
					mosquitto_FREE(mosq->tls_alpn_list);
					mosq->tls_alpn_buf = buf;
					mosq->tls_alpn_list = list;
					if(mbedtls_ssl_conf_alpn_protocols(mosq->ssl_ctx, mosq->tls_alpn_list) != 0){
						log__printf(mosq, MOSQ_LOG_WARNING, "Warning: Unable to configure ALPN protocols.");
					}
					buf = NULL; list = NULL;
				}
			}
			if(buf) mosquitto_FREE(buf);
			if(list) mosquitto_FREE(list);
		}
		/* 校验模式：0 = 不校验证书；非 0 = 校验证书链 + 主机名 */
		mbedtls_ssl_conf_authmode(mosq->ssl_ctx,
				mosq->tls_cert_reqs == 0 ? MBEDTLS_SSL_VERIFY_NONE : MBEDTLS_SSL_VERIFY_REQUIRED);

		ret = net__tls_load_ca(mosq);
		if(ret != MOSQ_ERR_SUCCESS){
			mbedtls_ssl_config_free(mosq->ssl_ctx);
			mosquitto_FREE(mosq->ssl_ctx);
			return MOSQ_ERR_TLS;
		}
		if(mosq->ca_chain){
			mbedtls_ssl_conf_ca_chain(mosq->ssl_ctx, mosq->ca_chain, NULL);
		}

		if(mosq->tls_certfile && mosq->tls_keyfile){
			mosq->client_cert = (mbedtls_x509_crt *)mosquitto_calloc(1, sizeof(mbedtls_x509_crt));
			mosq->client_key = (mbedtls_pk_context *)mosquitto_calloc(1, sizeof(mbedtls_pk_context));
			if(!mosq->client_cert || !mosq->client_key){
				return MOSQ_ERR_NOMEM;
			}
			mbedtls_x509_crt_init(mosq->client_cert);
			mbedtls_pk_init(mosq->client_key);
			ret = mbedtls_x509_crt_parse_file(mosq->client_cert, mosq->tls_certfile);
			if(ret < 0){
				log__printf(mosq, MOSQ_LOG_ERR, "Error: Unable to load client certificate \"%s\".", mosq->tls_certfile);
				return MOSQ_ERR_TLS;
			}
			/* 口令回调暂不支持（mbedtls_pk_parse_keyfile 的 password 传 NULL） */
			ret = mbedtls_pk_parse_keyfile(mosq->client_key, mosq->tls_keyfile, NULL);
			if(ret != 0){
				log__printf(mosq, MOSQ_LOG_ERR, "Error: Unable to load client key file \"%s\" (%d).", mosq->tls_keyfile, ret);
				return MOSQ_ERR_TLS;
			}
			ret = mbedtls_ssl_conf_own_cert(mosq->ssl_ctx, mosq->client_cert, mosq->client_key);
			if(ret != 0){
				log__printf(mosq, MOSQ_LOG_ERR, "Error: Unable to configure client certificate/key (%d).", ret);
				return MOSQ_ERR_TLS;
			}
		}
	}

	return MOSQ_ERR_SUCCESS;
}


int net__socket_connect_tls(struct mosquitto *mosq)
{
	/* mbedtls 在首次 ssl_write/read 时自动推进握手，这里无需额外动作 */
	UNUSED(mosq);
	return MOSQ_ERR_SUCCESS;
}

/* 释放 mbedtls 相关的全部资源（mosquitto__destroy 调用）。 */
void net__tls_free(struct mosquitto *mosq)
{
	if(!mosq) return;
	if(mosq->ssl){
		mbedtls_ssl_free(mosq->ssl);
		mosquitto_FREE(mosq->ssl);
	}
	if(mosq->ssl_ctx){
		mbedtls_ssl_config_free(mosq->ssl_ctx);
		mosquitto_FREE(mosq->ssl_ctx);
	}
	if(mosq->ca_chain){
		mbedtls_x509_crt_free(mosq->ca_chain);
		mosquitto_FREE(mosq->ca_chain);
	}
	if(mosq->tls_alpn_buf){
		mosquitto_FREE(mosq->tls_alpn_buf);
		mosq->tls_alpn_buf = NULL;
	}
	if(mosq->tls_alpn_list){
		mosquitto_FREE(mosq->tls_alpn_list);
		mosq->tls_alpn_list = NULL;
	}
	if(mosq->client_cert){
		mbedtls_x509_crt_free(mosq->client_cert);
		mosquitto_FREE(mosq->client_cert);
	}
	if(mosq->client_key){
		mbedtls_pk_free(mosq->client_key);
		mosquitto_FREE(mosq->client_key);
	}
	mosq->ssl = NULL;
	mosq->ssl_ctx = NULL;
	mosq->ca_chain = NULL;
	mosq->client_cert = NULL;
	mosq->client_key = NULL;
}
#endif


int net__socket_connect_step3(struct mosquitto *mosq, const char *host)
{
#ifdef WITH_TLS
	int rc = net__init_ssl_ctx(mosq);
	if(rc){
		net__socket_close(mosq);
		return rc;
	}
	if(mosq->ssl_ctx){
		if(mosq->ssl){
			mbedtls_ssl_free(mosq->ssl);
			mosquitto_FREE(mosq->ssl);
			mosq->ssl = NULL;
		}
		mosq->ssl = (mbedtls_ssl_context *)mosquitto_calloc(1, sizeof(mbedtls_ssl_context));
		if(!mosq->ssl){
			net__socket_close(mosq);
			return MOSQ_ERR_NOMEM;
		}
		mbedtls_ssl_init(mosq->ssl);
		rc = mbedtls_ssl_setup(mosq->ssl, mosq->ssl_ctx);
		if(rc != 0){
			log__printf(mosq, MOSQ_LOG_ERR, "Error: mbedtls_ssl_setup failed (%d).", rc);
			net__socket_close(mosq);
			return MOSQ_ERR_TLS;
		}
		mbedtls_ssl_set_bio(mosq->ssl, mosq, net__tls_bio_send, net__tls_bio_recv, NULL);
		/* 主机名用于 SNI + 证书主机名校验；insecure 时显式传 NULL 表示只校验证书链。
		 * mbedtls 4.x 在 VERIFY_REQUIRED 下若从未调用 set_hostname 会直接报错。 */
		rc = mbedtls_ssl_set_hostname(mosq->ssl, mosq->tls_insecure ? NULL : host);
		if(rc != 0){
			log__printf(mosq, MOSQ_LOG_ERR, "Error: mbedtls_ssl_set_hostname failed (%d).", rc);
			net__socket_close(mosq);
			return MOSQ_ERR_TLS;
		}
	}
#else
	UNUSED(mosq);
	UNUSED(host);
#endif
	return MOSQ_ERR_SUCCESS;
}


/* Create a socket and connect it to 'ip' on port 'port'.  */
int net__socket_connect(struct mosquitto *mosq, const char *host, uint16_t port, const char *bind_address, bool blocking)
{
	int rc, rc2;

	if(!mosq || !host){
		return MOSQ_ERR_INVAL;
	}

	rc = net__try_connect(host, port, &mosq->sock, bind_address, blocking);
	if(rc > 0){
		return rc;
	}

	if(mosq->tcp_nodelay && port){
		int flag = 1;
		if(setsockopt(mosq->sock, IPPROTO_TCP, TCP_NODELAY, (const void *)&flag, sizeof(int)) != 0){
			log__printf(mosq, MOSQ_LOG_WARNING, "Warning: Unable to set TCP_NODELAY.");
		}
	}

#if defined(WITH_SOCKS) && !defined(WITH_BROKER)
	if(!mosq->socks5_host)
#endif
	{
		rc2 = net__socket_connect_step3(mosq, host);
		if(rc2){
			return rc2;
		}
	}

	return rc;
}


#ifdef WITH_TLS

/* 把 mbedtls 的 WANT_READ/WANT_WRITE/EOF 转成 mosquitto 期待的 errno 语义。 */
static void net__handle_ssl(struct mosquitto *mosq, int ret)
{
	if(ret == MBEDTLS_ERR_SSL_WANT_READ){
		errno = EAGAIN;
	}else if(ret == MBEDTLS_ERR_SSL_WANT_WRITE){
		mosq->want_write = true;
		errno = EAGAIN;
	}else if(ret == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY){
		errno = COMPAT_ECONNRESET;
	}else if(ret == MBEDTLS_ERR_SSL_CONN_EOF || ret == 0){
		errno = COMPAT_ECONNRESET;
	}else{
		char ebuf[128];
		ebuf[0] = '\0';
		(void)mbedtls_strerror(ret, ebuf, sizeof(ebuf));
		log__printf(mosq, MOSQ_LOG_ERR, "TLS error %d (%s)", ret, ebuf);
		errno = EPROTO;
	}
#ifdef WIN32
	WSASetLastError(errno);
#endif
}
#endif


ssize_t net__read(struct mosquitto *mosq, void *buf, size_t count)
{
#ifdef WITH_TLS
	int ret;
#endif
	assert(mosq);
	errno = 0;
#if defined(WITH_TLS) && defined(WIN32)
	WSASetLastError(0);
#endif
#ifdef WITH_TLS
	if(mosq->ssl){
		do{
			ret = mbedtls_ssl_read(mosq->ssl, (unsigned char *)buf, count);
		}while(ret == MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET);
		if(ret == MBEDTLS_ERR_SSL_WANT_READ || ret == MBEDTLS_ERR_SSL_WANT_WRITE){
			mosq->want_write = (ret == MBEDTLS_ERR_SSL_WANT_WRITE);
			mosq->tls_want_read = (ret == MBEDTLS_ERR_SSL_WANT_READ);
			errno = EAGAIN;
#ifdef WIN32
			WSASetLastError(errno);
#endif
			return -1;
		}
		if(ret == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY){
			return 0;   /* 对端正常关闭，调用方按 EOF 处理 */
		}
		if(ret < 0){
			net__handle_ssl(mosq, ret);
			return -1;
		}
		mosq->tls_want_read = false;
		return (ssize_t)ret;
	}else
#endif
	{
		/* Call normal read/recv */

#ifndef WIN32
		return read(mosq->sock, buf, count);
#else
		return recv(mosq->sock, buf, count, 0);
#endif
	}
}


ssize_t net__write(struct mosquitto *mosq, const void *buf, size_t count)
{
#ifdef WITH_TLS
	int ret;
#endif
	assert(mosq);

	errno = 0;
#if defined(WITH_TLS) && defined(WIN32)
	WSASetLastError(0);
#endif
#ifdef WITH_TLS
	if(mosq->ssl){
		mosq->want_write = false;
		do{
			ret = mbedtls_ssl_write(mosq->ssl, (const unsigned char *)buf, count);
		}while(ret == MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET);
		if(ret == MBEDTLS_ERR_SSL_WANT_READ){
			mosq->tls_want_read = true;
			mosq->want_write = false;
			errno = EAGAIN;
#ifdef WIN32
			WSASetLastError(errno);
#endif
			return -1;
		}
		if(ret == MBEDTLS_ERR_SSL_WANT_WRITE){
			mosq->want_write = true;
			mosq->tls_want_read = false;
			errno = EAGAIN;
#ifdef WIN32
			WSASetLastError(errno);
#endif
			return -1;
		}
		if(ret < 0){
			net__handle_ssl(mosq, ret);
			return -1;
		}
		mosq->tls_want_read = false;
		return (ssize_t)ret;
	}else
	/* Call normal write/send */
#endif
	{
		return send(mosq->sock, buf, count, MSG_NOSIGNAL);
	}
}


int net__socket_nonblock(mosq_sock_t *sock)
{
#ifndef WIN32
	int opt;
	/* Set non-blocking */
	opt = fcntl(*sock, F_GETFL, 0);
	if(opt == -1){
		COMPAT_CLOSE(*sock);
		*sock = INVALID_SOCKET;
		return MOSQ_ERR_ERRNO;
	}
	if(fcntl(*sock, F_SETFL, opt | O_NONBLOCK) == -1){
		/* If either fcntl fails, don't want to allow this client to connect. */
		COMPAT_CLOSE(*sock);
		*sock = INVALID_SOCKET;
		return MOSQ_ERR_ERRNO;
	}
#else
	unsigned long opt = 1;
	if(ioctlsocket(*sock, FIONBIO, &opt)){
		COMPAT_CLOSE(*sock);
		*sock = INVALID_SOCKET;
		return MOSQ_ERR_ERRNO;
	}
#endif
	return MOSQ_ERR_SUCCESS;
}


#ifndef WITH_BROKER


int net__socketpair(mosq_sock_t *pairR, mosq_sock_t *pairW)
{
#ifdef WIN32
	int family[2] = {AF_INET, AF_INET6};
	int i;
	struct sockaddr_storage ss;
	struct sockaddr_in *sa = (struct sockaddr_in *)&ss;
	struct sockaddr_in6 *sa6 = (struct sockaddr_in6 *)&ss;
	socklen_t ss_len;
	mosq_sock_t spR, spW;

	mosq_sock_t listensock;

	*pairR = INVALID_SOCKET;
	*pairW = INVALID_SOCKET;

	for(i=0; i<2; i++){
		memset(&ss, 0, sizeof(ss));
		if(family[i] == AF_INET){
			sa->sin_family = family[i];
			sa->sin_addr.s_addr = htonl(INADDR_LOOPBACK);
			sa->sin_port = 0;
			ss_len = sizeof(struct sockaddr_in);
		}else if(family[i] == AF_INET6){
			sa6->sin6_family = family[i];
			sa6->sin6_addr = in6addr_loopback;
			sa6->sin6_port = 0;
			ss_len = sizeof(struct sockaddr_in6);
		}else{
			return MOSQ_ERR_INVAL;
		}

		listensock = socket(family[i], SOCK_STREAM, IPPROTO_TCP);
		if(listensock == -1){
			continue;
		}

		if(bind(listensock, (struct sockaddr *)&ss, ss_len) == -1){
			COMPAT_CLOSE(listensock);
			continue;
		}

		if(listen(listensock, 1) == -1){
			COMPAT_CLOSE(listensock);
			continue;
		}
		memset(&ss, 0, sizeof(ss));
		ss_len = sizeof(ss);
		if(getsockname(listensock, (struct sockaddr *)&ss, &ss_len) < 0){
			COMPAT_CLOSE(listensock);
			continue;
		}

		if(family[i] == AF_INET){
			sa->sin_family = family[i];
			sa->sin_addr.s_addr = htonl(INADDR_LOOPBACK);
			ss_len = sizeof(struct sockaddr_in);
		}else if(family[i] == AF_INET6){
			sa6->sin6_family = family[i];
			sa6->sin6_addr = in6addr_loopback;
			ss_len = sizeof(struct sockaddr_in6);
		}

		spR = socket(family[i], SOCK_STREAM, IPPROTO_TCP);
		if(spR == -1){
			COMPAT_CLOSE(listensock);
			continue;
		}
		if(net__socket_nonblock(&spR)){
			COMPAT_CLOSE(listensock);
			continue;
		}
		if(connect(spR, (struct sockaddr *)&ss, ss_len) < 0){
			WINDOWS_SET_ERRNO();
			if(errno != EINPROGRESS && errno != COMPAT_EWOULDBLOCK){
				COMPAT_CLOSE(spR);
				COMPAT_CLOSE(listensock);
				continue;
			}
		}
		spW = accept(listensock, NULL, 0);
		if(spW == -1){
			WINDOWS_SET_ERRNO();
			if(errno != EINPROGRESS && errno != COMPAT_EWOULDBLOCK){
				COMPAT_CLOSE(spR);
				COMPAT_CLOSE(listensock);
				continue;
			}
		}

		if(net__socket_nonblock(&spW)){
			COMPAT_CLOSE(spR);
			COMPAT_CLOSE(listensock);
			continue;
		}
		COMPAT_CLOSE(listensock);

		*pairR = spR;
		*pairW = spW;
		return MOSQ_ERR_SUCCESS;
	}
	return MOSQ_ERR_UNKNOWN;
#else
	int sv[2];

	*pairR = INVALID_SOCKET;
	*pairW = INVALID_SOCKET;

	if(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == -1){
		return MOSQ_ERR_ERRNO;
	}
	if(net__socket_nonblock(&sv[0])){
		COMPAT_CLOSE(sv[1]);
		return MOSQ_ERR_ERRNO;
	}
	if(net__socket_nonblock(&sv[1])){
		COMPAT_CLOSE(sv[0]);
		return MOSQ_ERR_ERRNO;
	}
	*pairR = sv[0];
	*pairW = sv[1];
	return MOSQ_ERR_SUCCESS;
#endif
}
#endif

#ifndef WITH_BROKER


void *mosquitto_ssl_get(struct mosquitto *mosq)
{
#ifdef WITH_TLS
	return mosq->ssl;
#else
	UNUSED(mosq);

	return NULL;
#endif
}
#endif
