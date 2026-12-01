<#
.SYNOPSIS
    SPFM NuttX 板的 PowerShell 客户端。

.DESCRIPTION
    两个通道，分工明确：

      串口 COM7   发命令、看打印   <- 这个脚本干的活
      HID         传文件、远程执行  <- 交给 build\rpfm_fs.exe

    串口必须拉 DTR + RTS，否则一个字节都收不到（看起来像板子死了）。
    本脚本自动拉。

.EXAMPLE
    .\nsh.ps1 help
    .\nsh.ps1 cmd "uname -a"
    .\nsh.ps1 screen off
    .\nsh.ps1 screen on
    .\nsh.ps1 screen test
    .\nsh.ps1 screen text PSTXT 90
    .\nsh.ps1 screen music
    .\nsh.ps1 whistle scan
    .\nsh.ps1 ls
    .\nsh.ps1 put .\nuttx-build\tmp\hello.elf /hello
    .\nsh.ps1 run /hello
    1..9 | ForEach-Object { .\nsh.ps1 cmd "ps" }
#>

[CmdletBinding()]
param(
    [Parameter(Position = 0)][string]$Action = 'help',
    [Parameter(Position = 1)][string]$Arg1,
    [Parameter(Position = 2)][string]$Arg2,
    [Parameter(Position = 3)][string]$Arg3,
    [string]$Port = 'COM7',
    [int]$Baud = 115200,
    [int]$TimeoutSec = 25
)

$ErrorActionPreference = 'Stop'

# ---------------------------------------------------------------- 路径

$RepoRoot = Split-Path -Parent $PSScriptRoot
if (-not (Test-Path (Join-Path $RepoRoot 'build\rpfm_fs.exe'))) {
    # 脚本可能被放在仓库根目录下运行
    $RepoRoot = (Get-Location).Path
}
$RpfmFs     = Join-Path $RepoRoot 'build\rpfm_fs.exe'
$RpfmBootsel = Join-Path $RepoRoot 'build\rpfm_bootsel.exe'

# ---------------------------------------------------------------- 串口

function Connect-Board {
    param([string]$Name = $Port, [int]$Rate = $Baud)

    if (-not [System.IO.Ports.SerialPort]::GetPortNames() -contains $Name) {
        $have = [System.IO.Ports.SerialPort]::GetPortNames() -join ', '
        throw "找不到 $Name。当前串口: $have`n换固件后端口号会变，先跑: .\nsh.ps1 ports"
    }

    $sp = New-Object System.IO.Ports.SerialPort $Name, $Rate,
          ([System.IO.Ports.Parity]::None), 8, ([System.IO.Ports.StopBits]::One)
    $sp.ReadTimeout  = 300
    $sp.WriteTimeout = 2000
    $sp.DtrEnable    = $true
    $sp.RtsEnable    = $true
    $sp.NewLine      = "`r`n"
    $sp.Open()
    Start-Sleep -Milliseconds 400
    $sp.DiscardInBuffer()
    $sp
}

# 读到提示符 "nsh>" 或者超时为止。返回解码后的整段文本。
function Read-UntilPrompt {
    param($Sp, [int]$Seconds = 25)

    $sb  = New-Object System.Text.StringBuilder
    $end = (Get-Date).AddSeconds($Seconds)

    while ((Get-Date) -lt $end) {
        try {
            $chunk = $Sp.ReadExisting()
        } catch {
            $chunk = ''
        }
        if ($chunk) {
            [void]$sb.Append($chunk)
            # 提示符后面跟着 ESC[K 清行序列，先剥掉再匹配
            $plain = $sb.ToString() -replace ([char]27 + '\[[0-9;]*[A-Za-z]'), ''
            if ($plain -match 'nsh>\s*$') { break }
        } else {
            Start-Sleep -Milliseconds 60
        }
    }
    $sb.ToString()
}

# 去掉回显、ANSI 转义、多余空行
function Clean-Output {
    param([string]$Text, [string]$Echo)

    if (-not $Text) { return '' }
    # PS 5.1 不认 "`e"（那是 PS 6+ 的写法），必须用 [char]27
    $t = $Text -replace ([char]27 + '\[[0-9;]*[A-Za-z]'), ''
    if ($Echo) {
        $t = $t -replace [regex]::Escape($Echo), ''
    }
    $t = $t -replace "`r", ''
    # 去掉只有提示符的行（可能是 "nsh> " 带尾空格）
    $lines = $t -split "`n" | ForEach-Object { $_.TrimEnd() } |
             Where-Object { $_ -ne '' -and $_ -notmatch '^nsh>$' }
    $lines -join "`n"
}

# 发一条命令，返回干净输出
function Invoke-Board {
    param([string]$Command, [int]$Seconds = 25, $Sp)

    $own = $false
    if (-not $Sp) { $Sp = Connect-Board; $own = $true }

    try {
        $Sp.DiscardInBuffer()
        $Sp.Write("$Command`r`n")
        $raw = Read-UntilPrompt -Sp $Sp -Seconds $Seconds
        Clean-Output -Text $raw -Echo $Command
    } finally {
        if ($own -and $Sp.IsOpen) { $Sp.Close(); $Sp.Dispose() }
    }
}

# ---------------------------------------------------------------- HID

# 板子上的路径永远是 /xxx 形式（littlefs 卷根）。
# 绝对不能在 Git Bash 里被 MSYS 改写成本机路径 —— 所以这里统一成
# 反斜杠形式再交给 rpfm_fs，避免任何 shell 层面的路径转换。
function ConvertTo-RemotePath {
    param([string]$P)
    if (-not $P) { return $P }
    if ($P -match '^[A-Za-z]:') {
        throw "远程路径不能是本机路径: $P"
    }
    # 统一成 /xxx。反斜杠在正则里是转义符，所以用 Replace 的两个字符形式。
    $P = $P.Replace([char]92, [char]47)
    if (-not $P.StartsWith('/')) { $P = '/' + $P }
    $P
}

function Resolve-LocalPath {
    param([string]$P)
    $f = Get-Item -LiteralPath $P -ErrorAction Stop
    $f.FullName
}

function Invoke-Hid {
    param([string[]]$Args2)

    if (-not (Test-Path $RpfmFs)) {
        throw "找不到 $RpfmFs`n先跑 bash rp2350/scripts/build_probes.sh"
    }
    # 关掉 PowerShell 自己的通配展开，参数原样交给 exe
    & $RpfmFs @Args2
    if ($LASTEXITCODE -ne 0) { throw "rpfm_fs 退出码 $LASTEXITCODE" }
}

# ---------------------------------------------------------------- 帮助

function Show-Help {
@'
用法: .\nsh.ps1 <命令> [参数...]

串口（COM7，发命令 / 看打印）
  cmd  "<任意 nsh 命令>"   原样发一条
  ls   [路径]              列目录（默认 /）
  ps / free / df           快捷命令
  reboot                   软重启

屏幕（都是运行期参数，不烧固件）
  screen off               关显示（0xAE）。电荷泵空载，啸叫一起消失
  screen on                开显示（0xAF）。内容还在，就是关之前那一屏
  screen test              自检图案：16 页全亮 + 等距竖缝
  screen text [文件] [角]  显示文本；文件默认 PSTXT，角 0/90/180/270
  screen music             对比度调制的音阶（基线）
  screen whistle scan      扫 0xD5，听刺耳音的音高变不变
  screen whistle gate HZ   整屏通断调制，音量最大
  screen whistle d5 HZ     直接调制载体频率（只在 scan 说"变了"时有用）

文件（走 HID，绝不走串口）
  put  <本地> <远程>       上传
  get  <远程> <本地>       下载
  rm   <远程>              删除
  stat <远程>              看大小
  hidls [路径]             列目录（HID 通道）
  run  <远程 ELF>          执行（走串口，能打回 printf）

其它
  ports                    列所有串口
  bootsel                  免按键进 BOOTSEL
  help                     这份帮助

例子
  .\nsh.ps1 screen off
  .\nsh.ps1 screen text PSTXT 90
  .\nsh.ps1 screen whistle scan
  .\nsh.ps1 cmd "ps"
  .\nsh.ps1 put .\nuttx-build\tmp\hello.elf /hello
'@
}

# ---------------------------------------------------------------- 分发

try {
    switch ($Action.ToLower()) {

        'help'   { Show-Help }
        '-h'     { Show-Help }
        '--help' { Show-Help }

        'ports' {
            [System.IO.Ports.SerialPort]::GetPortNames() | ForEach-Object {
                $p = $_
                $desc = ''
                try {
                    $desc = (Get-CimInstance Win32_SerialPort -Filter "DeviceID='$p'" |
                             Select-Object -ExpandProperty Caption -ErrorAction SilentlyContinue)
                } catch { }
                "{0,-6} {1}" -f $p, $desc
            }
        }

        'cmd' {
            if (-not $Arg1) { throw "cmd 需要一条命令，例: .\nsh.ps1 cmd `"uname -a`"" }
            Invoke-Board -Command $Arg1 -Seconds $TimeoutSec
        }

        'ls' {
            $p = if ($Arg1) { $Arg1 } else { '/' }
            Invoke-Board -Command "ls $p" -Seconds $TimeoutSec
        }

        'ps'     { Invoke-Board -Command 'ps'   -Seconds $TimeoutSec }
        'free'   { Invoke-Board -Command 'free' -Seconds $TimeoutSec }
        'df'     { Invoke-Board -Command 'df'   -Seconds $TimeoutSec }
        'reboot' { Invoke-Board -Command 'reboot' -Seconds 5 | Out-Null; 'reboot sent' }

        'screen' {
            $sub = if ($Arg1) { $Arg1.ToLower() } else { 'help' }
            switch ($sub) {
                'off'  { Invoke-Board -Command '/mnt/xipfs/oled_console --off' -Seconds 10 }
                'on'   { Invoke-Board -Command '/mnt/xipfs/oled_console --on'  -Seconds 10 }
                'test' { Invoke-Board -Command '/mnt/xipfs/oled_console --test' -Seconds $TimeoutSec }
                'music' {
                    Invoke-Board -Command '/mnt/xipfs/oled_music' -Seconds 40
                }
                'whistle' {
                    $mode = if ($Arg2) { $Arg2.ToLower() } else { 'scan' }
                    $hz   = $Arg3
                    $c = if ($hz) { "/mnt/xipfs/oled_whistle $mode $hz" }
                         else     { "/mnt/xipfs/oled_whistle $mode" }
                    $sec = if ($mode -eq 'scan') { 30 } else { 40 }
                    Invoke-Board -Command $c -Seconds $sec
                }
                'text' {
                    $f = if ($Arg2) { $Arg2 } else { 'PSTXT' }
                    $r = if ($Arg3) { $Arg3 } else { '0' }
                    Invoke-Board -Command "/mnt/xipfs/oled_console /mnt/xipfs/$f $r" -Seconds $TimeoutSec
                }
                default {
@'
screen off | on | test | text [文件] [角] | music | whistle scan|gate|d5 [Hz]
'@
                }
            }
        }

        'put' {
            if (-not $Arg1 -or -not $Arg2) { throw "用法: .\nsh.ps1 put <本地> <远程>" }
            Invoke-Hid @('put', (Resolve-LocalPath $Arg1), (ConvertTo-RemotePath $Arg2))
        }
        'get' {
            if (-not $Arg1 -or -not $Arg2) { throw "用法: .\nsh.ps1 get <远程> <本地>" }
            Invoke-Hid @('get', (ConvertTo-RemotePath $Arg1), (Resolve-LocalPath (Split-Path -Parent $Arg2)))
        }
        'rm' {
            if (-not $Arg1) { throw "用法: .\nsh.ps1 rm <远程>" }
            Invoke-Hid @('rm', (ConvertTo-RemotePath $Arg1))
        }
        'stat' {
            if (-not $Arg1) { throw "用法: .\nsh.ps1 stat <远程>" }
            Invoke-Hid @('stat', (ConvertTo-RemotePath $Arg1))
        }
        'run' {
            # 走串口执行，不走 HID 的 CMD_APP_RUN。
            # CMD_APP_RUN 需要板级实现（rp23xx_fscmd.c 里没有这个 case），
            # 现在发过去是 "no reply from board"。串口执行是一直可用的，
            # 而且能把 printf 打回来 —— 调试时这个比 HID 有用得多。
            if (-not $Arg1) { throw "用法: .\nsh.ps1 run <远程 ELF>" }
            $remote = ConvertTo-RemotePath $Arg1
            Invoke-Board -Command "/mnt/xipfs$remote" -Seconds $TimeoutSec
        }
        'hidls' {
            $p = if ($Arg1) { $Arg1 } else { '/' }
            Invoke-Hid @('ls', (ConvertTo-RemotePath $p))
        }

        'bootsel' {
            if (-not (Test-Path $RpfmBootsel)) { throw "找不到 $RpfmBootsel" }
            & $RpfmBootsel
            'then copy the uf2 to the BOOTSEL drive'
        }

        default {
            "未知命令: $Action"
            Show-Help
            exit 2
        }
    }
}
catch {
    Write-Error $_.Exception.Message
    exit 1
}
