$path = '\\.\G:'
$fs = [System.IO.File]::Open($path, 'Open', 'Read', 'ReadWrite')
$b = New-Object byte[] 512
$fs.Read($b, 0, 512) | Out-Null
$fs.Close()

$bps   = [BitConverter]::ToUInt16($b, 11)
$spc   = [int]$b[13]
$rsvd  = [BitConverter]::ToUInt16($b, 14)
$nfat  = [int]$b[16]
$root  = [BitConverter]::ToUInt16($b, 17)
$tot16 = [BitConverter]::ToUInt16($b, 19)
$fatsz = [BitConverter]::ToUInt16($b, 22)
$tot32 = [BitConverter]::ToUInt32($b, 32)

$tot = if ($tot16 -ne 0) { $tot16 } else { $tot32 }
$rootsec = [math]::Ceiling($root * 32 / $bps)
$data = $tot - ($rsvd + $nfat * $fatsz + $rootsec)
$clusters = [math]::Floor($data / $spc)

Write-Output ("bytes/sector  : $bps")
Write-Output ("sectors/clust : $spc  -> $($bps * $spc) bytes per cluster")
Write-Output ("FATs          : $nfat   FAT size $fatsz sectors")
Write-Output ("total sectors : $tot")
Write-Output ("data sectors  : $data")
Write-Output ("clusters      : $clusters")
$type = if ($clusters -lt 4085) { "FAT12" } elseif ($clusters -lt 65525) { "FAT16" } else { "FAT32" }
Write-Output ("=> FAT type   : $type")
