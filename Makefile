# ==============================================================
#  CIMTools —— 环境文件驱动的构建
#  1) msvc_env.bat 缺失 / 比生成器旧 -> 调 export_msvc.bat -gen 重新探测
#  2) 构建时 call msvc_env.bat 加载环境 -> 再执行 msbuild
#  !! recipe 行必须以 TAB 开头，不能是空格 !!
# ==============================================================
SHELL := cmd.exe

ENVFILE := msvc_env.bat
GENBAT  := export_msvc.bat

# V=0 (默认)：minimal，每个源文件只打一行文件名（警告/错误照常打）
# V=1       ：normal，额外打每个文件的完整编译命令行（/I /D /Fo …）
# V=2       ：detailed，再加任务级细节（排错用）
ifeq ($(V),2)
AT :=
MSBVERB := detailed
else ifeq ($(V),1)
AT :=
MSBVERB := normal
else
AT := @
MSBVERB := minimal
endif

PROJ     := win32\CIMTools.vcxproj
CONFIG   := Release
PLATFORM := x64
OUTDIR   := win32\$(PLATFORM)\$(CONFIG)
TARGET   := CIMTools.exe
MSBFLAGS := /nologo /v:$(MSBVERB) /p:Configuration=$(CONFIG) /p:Platform=$(PLATFORM)

# 脚本资源包：lua/api + lua/examples + lua/plugins → assets/lua.pak（作为 RCDATA
# 编进 exe，见 assets/app.rc 与 lua/resource/lua_pack.c）。make_pack.py 自己按
# 源文件摘要判断有没有变，没变就立刻退出，所以每次构建都跑它不会有额外开销。
PACKPY   := lua\resource\make_pack.py

# 环境加载前缀：call 环境脚本，与命令同处一行保证同一个 cmd 进程
#
# 先清掉小写的代理变量：MSBuild 的 CL 任务会把环境变量塞进一个大小写不敏感的
# Hashtable，若同时存在 HTTPS_PROXY 与 https_proxy（Git Bash 里 export 小写、
# 系统里是大写时很常见），就会抛
#   MSB6001: 已添加项。字典中的关键字:"HTTPS_PROXY"所添加的关键字:"https_proxy"
# 编译不需要网络，这里直接去掉小写那份。
CLEANPROXY := set "http_proxy=" & set "https_proxy=" & set "all_proxy=" &
LOADENV := $(CLEANPROXY) call "$(ENVFILE)" &&

.PHONY: all clean rebuild env env-show env-refresh pack

# make 无参数时默认走 all。必须显式声明：Makefile 里第一条规则是
# $(ENVFILE)，make 会拿它当默认目标，于是只提示 "msvc_env.bat is up to date"
.DEFAULT_GOAL := all

# --- 环境文件：缺失或生成器更新时自动重建 ---
$(ENVFILE): $(GENBAT)
	@echo [env] Probing MSVC Environment ...
	@call "$(GENBAT)" -gen "$(ENVFILE)"

all: $(ENVFILE) pack
	$(AT)$(LOADENV) msbuild "$(PROJ)" $(MSBFLAGS)
	$(AT)copy /Y "$(OUTDIR)\$(TARGET)" "$(TARGET)" || (echo [make] copy failed: "$(TARGET)" is locked, close it and retry & exit /b 1)

# 打脚本资源包。没有 python 就沿用仓库里已提交的 assets\lua.pak —— 构建本身不
# 依赖 Python，只是资源会停在上一版；有 python 但脚本报错则让构建失败，否则
# rc.exe 拿到的可能是旧包（甚至没有包），错得很难查。
pack:
	@where python >nul 2>nul || (echo [make] python not found, keep existing assets\lua.pak & exit /b 0)
	@python "$(PACKPY)" || (echo [make] pack failed: assets\lua.pak may be stale & exit /b 1)

clean: $(ENVFILE)
	$(AT)$(LOADENV) msbuild "$(PROJ)" $(MSBFLAGS) /t:Clean

# 一次环境加载干完，比 clean+all 省一轮
rebuild: $(ENVFILE) pack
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
