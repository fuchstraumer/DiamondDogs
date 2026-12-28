@echo off
rem Builds Debug targets in build/ninja-clang-cl: cc-build.cmd content_compiler_tests ContentGpuTest
set "PATH=C:\Program Files (x86)\Microsoft Visual Studio\Installer;%PATH%"
call "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat" >nul
set "PATH=C:\VulkanSDK\1.4.357.0\Bin;%PATH%"
cd /d "%~dp0..\.."
cmake --build build/ninja-clang-cl --config Debug --target %*
exit /b %errorlevel%
