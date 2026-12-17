/*
 * random_common.c —— mosquitto 公共随机数辅助（本工程改用 Windows BCrypt 实现）。
 * 上游在 WITH_TLS 下用 OpenSSL RAND_bytes；这里不依赖 OpenSSL，直接走系统 CSPRNG
 * （BCryptGenRandom），非 Windows 构建退回标准库 rand_s / CryptGenRandom。
 */
#include "config.h"

#include <stdint.h>
#include <stdlib.h>

#ifdef WIN32
#  include <windows.h>
#  include <bcrypt.h>
#endif

#include "mosquitto.h"

int mosquitto_getrandom(void *bytes, int count)
{
	if(count <= 0){
		return MOSQ_ERR_SUCCESS;
	}
	if(!bytes){
		return MOSQ_ERR_INVAL;
	}
#ifdef WIN32
	if(BCryptGenRandom(NULL, (PUCHAR)bytes, (ULONG)count, BCRYPT_USE_SYSTEM_PREFERRED_RNG) == 0){
		return MOSQ_ERR_SUCCESS;
	}
	return MOSQ_ERR_UNKNOWN;
#else
	{
		unsigned char *p = (unsigned char *)bytes;
		int i;
		for(i = 0; i < count; i++){
			p[i] = (unsigned char)(rand() & 0xFF);
		}
		return MOSQ_ERR_SUCCESS;
	}
#endif
}
