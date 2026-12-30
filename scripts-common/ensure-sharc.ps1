param(
  [string]$SharcDir = (Join-Path $PSScriptRoot '..\submodules\sharc'),
  [switch]$VerifyOnly
)

$ErrorActionPreference = 'Stop'

# NVIDIA SHaRC 1.8.3, shader sources only. Its license does not allow redistributing the
# sources, so they are fetched from NVIDIA's repository instead of being committed here.
$version = '1.8.3'
$baseUrl = 'https://raw.githubusercontent.com/NVIDIA-RTX/SHARC/4e21b585c33c83d723ca9a1e11bbb1090d145793'
$files = [ordered]@{
  'include/HashGridCommon.h'   = '74585a8af1eee32c90c9f56ef0db5d50ca8929ac4d1fbc093ea8664957b02334'
  'include/HashGridTypes.h'    = 'f5a04ff7f7a511cb8ccd7150fdf39e689f10afa4c0c355982ef52f6859e9340f'
  'include/SharcCommon.h'      = '097e5238a3c3a3360d1e8685b56189a75b5c663dbdcc74383d5384c61b936a76'
  'include/SharcGlslHelpers.h' = 'a2498aabe6137f9b528907432d16c14ceddf5941c3cc059cb4c4bc74957d09dc'
  'include/SharcTypes.h'       = 'cde3f200e4e84f029968dffd9eede5228f2ae0b0bbc166d2babb1aa88dc044b3'
  'License.md'                 = '5575ad921bfe6027dc830887ff51ceb4097e31c2d538b6932cd4bbdf5c1899a9'
}
$SharcDir = [IO.Path]::GetFullPath($SharcDir)

function Test-SharcFile([string]$Path, [string]$Hash) {
  (Test-Path -LiteralPath $Path -PathType Leaf) -and ((Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash -eq $Hash)
}

$missing = @($files.Keys | Where-Object { -not (Test-SharcFile (Join-Path $SharcDir $_) $files[$_]) })
if ($missing.Count -eq 0) {
  Write-Host "[SHaRC] Verified SHaRC $version`: $SharcDir"
  return
}

if ($VerifyOnly) {
  throw "Missing or incorrect SHaRC $version files in $SharcDir`: $($missing -join ', '). Run Build-X64ReleaseNow.ps1 without -NoDepsFetch to fetch them."
}

foreach ($file in $missing) {
  $path = Join-Path $SharcDir $file
  New-Item -ItemType Directory -Path (Split-Path -Parent $path) -Force | Out-Null
  $downloadPath = $path + '.' + [guid]::NewGuid().ToString('N') + '.download'
  try {
    Write-Host "[SHaRC] Downloading $file from NVIDIA"
    Invoke-WebRequest -Uri "$baseUrl/$file" -OutFile $downloadPath -UseBasicParsing -TimeoutSec 60
    if (-not (Test-SharcFile $downloadPath $files[$file])) {
      throw "SHaRC download failed SHA-256 verification: $baseUrl/$file"
    }
    Move-Item -LiteralPath $downloadPath -Destination $path -Force
  } finally {
    if (Test-Path -LiteralPath $downloadPath) {
      Remove-Item -LiteralPath $downloadPath -Force
    }
  }
}
Write-Host "[SHaRC] Installed SHaRC $version`: $SharcDir"
