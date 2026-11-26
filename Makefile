.PHONY:all clean

all:
	@msbuild .\win32\CIMTools.vcxproj /p:Configuration=Release /p:Platform=x64
	@copy /Y .\win32\x64\Release\CIMTools.exe

clean:
	@msbuild .\win32\CIMTools.vcxproj /p:Configuration=Release /p:Platform=x64 /t:Clean
