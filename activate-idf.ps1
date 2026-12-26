# 在当前 PowerShell 会话中加载 ESP-IDF 环境
# 用法: . .\activate-idf.ps1
# 如工具路径不同，修改下面三个变量即可。

# 清理从 Git Bash/MSYS 继承的环境变量，避免 ESP-IDF 拒绝运行
foreach ($n in 'MSYSTEM','MINGW_PREFIX','MSYSTEM_PREFIX','MSYSTEM_CARCH','MSYSTEM_CHOST') {
    if (Test-Path -LiteralPath "Env:$n") { Remove-Item -LiteralPath "Env:$n" -ErrorAction SilentlyContinue }
}
$env:PYTHON_DIR = 'C:\Program Files\Python314'
$env:IDF_PATH = 'D:\Projects\tools\esp-idf-v5.5.4'
$env:IDF_TOOLS_PATH = (Join-Path $env:USERPROFILE '.espressif')

if (-not (Test-Path -LiteralPath $env:IDF_PATH)) {
    throw "未找到 ESP-IDF: $env:IDF_PATH，请修改本脚本中的 IDF_PATH 路径。"
}

$env:PATH = "$env:PYTHON_DIR;$env:PYTHON_DIR\Scripts;$env:PATH"
. (Join-Path $env:IDF_PATH 'export.ps1')

Write-Host ''
Write-Host "ESP-IDF 环境已加载: $env:IDF_PATH"
Write-Host '编译烧录示例:'
Write-Host '  idf.py -C D:\Projects\dev-hardware\esplay-neo-firmware\launcher build'
Write-Host '  idf.py -C D:\Projects\dev-hardware\esplay-neo-firmware\launcher -p COMx app-flash monitor'
