# ==============================================================
#  CIMTools —— 环境文件驱动的构建
#  1) msvc_env.bat 缺失 / 比生成器旧 -> 调 export_msvc.bat -gen 重新探测
#  2) 构建时 call msvc_env.bat 加载环境 -> 再执行 msbuild
#  !! recipe 行必须以 TAB 开头，不能是空格 !!
# ==============================================================
SHELL := cmd.exe

ENVFILE := msvc_env.bat
GENBAT  := export_msvc.bat

# V=0 (默认)：不回显命令行，MSBuild 用 normal，能看到逐文件编译
# V=1       ：回显命令行，MSBuild 用 detailed
ifeq ($(V),1)
AT :=
MSBVERB := detailed
else
AT := @
MSBVERB := normal
endif

PROJ     := win32\CIMTools.vcxproj
CONFIG   := Release
PLATFORM := x64
OUTDIR   := win32\$(PLATFORM)\$(CONFIG)
TARGET   := CIMTools.exe
MSBFLAGS := /nologo /v:$(MSBVERB) /p:Configuration=$(CONFIG) /p:Platform=$(PLATFORM)

# 环境加载前缀：call 环境脚本，与命令同处一行保证同一个 cmd 进程
#
# 先清掉小写的代理变量：MSBuild 的 CL 任务会把环境变量塞进一个大小写不敏感的
# Hashtable，若同时存在 HTTPS_PROXY 与 https_proxy（Git Bash 里 export 小写、
# 系统里是大写时很常见），就会抛
#   MSB6001: 已添加项。字典中的关键字:"HTTPS_PROXY"所添加的关键字:"https_proxy"
# 编译不需要网络，这里直接去掉小写那份。
CLEANPROXY := set "http_proxy=" & set "https_proxy=" & set "all_proxy=" &
LOADENV := $(CLEANPROXY) call "$(ENVFILE)" &&

.PHONY: all clean rebuild env env-show env-refresh

# make 无参数时默认走 all。必须显式声明：Makefile 里第一条规则是
# $(ENVFILE)，make 会拿它当默认目标，于是只提示 "msvc_env.bat is up to date"
.DEFAULT_GOAL := all

# --- 环境文件：缺失或生成器更新时自动重建 ---
$(ENVFILE): $(GENBAT)
	@echo [env] Probing MSVC Environment ...
	@call "$(GENBAT)" -gen "$(ENVFILE)"

all: $(ENVFILE)
	$(AT)$(LOADENV) msbuild "$(PROJ)" $(MSBFLAGS)
	$(AT)copy /Y "$(OUTDIR)\$(TARGET)" "$(TARGET)" || (echo [make] copy failed: "$(TARGET)" is locked, close it and retry & exit /b 1)

clean: $(ENVFILE)
	$(AT)$(LOADENV) msbuild "$(PROJ)" $(MSBFLAGS) /t:Clean

# 一次环境加载干完，比 clean+all 省一轮
rebuild: $(ENVFILE)
	$(AT)$(LOADENV) msbuild "$(PROJ)" $(MSBFLAGS) /t:Rebuild

# 验证环境是否加载成功
env: $(ENVFILE)
	@$(LOADENV) where msbuild

# 查看生成的环境脚本
env-show: $(ENVFILE)
	@type "$(ENVFILE)"

# 强制重新探测（VS 升级 / 换机器后执行）
env-refresh:
	-@del /Q "$(ENVFILE)" 2>nul
	@call "$(GENBAT)" -gen "$(ENVFILE)"
