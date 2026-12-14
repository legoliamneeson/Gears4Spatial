# Run from a Windows x64 packaging machine with Python 3.13 and pip.
$ErrorActionPreference = 'Stop'
$runtime = Join-Path $PSScriptRoot 'runtime'
if (Test-Path $runtime) { throw 'Move the previous runtime folder before preparing a fresh one.' }
$temp = New-Item -ItemType Directory -Path (Join-Path $env:TEMP ([guid]::NewGuid()))
try {
    $zip = Join-Path $temp 'python.zip'
    Invoke-WebRequest 'https://www.python.org/ftp/python/3.13.17/python-3.13.17-embed-amd64.zip' -OutFile $zip
    if ((Get-FileHash $zip).Hash -ne '9E35319BFFEDAB8B36AD44D8F377CB4F1733BCEC257A0B6D04D94F01486DDB38') { throw 'Python checksum mismatch' }
    $stage = Join-Path $temp 'runtime'
    Expand-Archive $zip $stage
    @('python313.zip', '.', '..') | Set-Content "$stage/python313._pth" -Encoding ascii
    'frida==17.25.1 --hash=sha256:8b605875b1646671989b60314c6c99b0cb350947154d0dc752f6f0c9959b456c' | Set-Content "$temp/requirements.txt" -Encoding ascii
    py -3.13 -m pip install --only-binary=:all: --require-hashes --no-compile --target $stage -r "$temp/requirements.txt"
    if ($LASTEXITCODE) { throw 'Frida installation failed' }
    & "$stage/python.exe" -B -c "import frida; assert frida.__version__ == '17.25.1'"
    if ($LASTEXITCODE) { throw 'Runtime check failed' }
    Move-Item -LiteralPath $stage -Destination $runtime
} finally {
    if ($temp.Parent.FullName -eq [IO.Path]::GetFullPath($env:TEMP).TrimEnd('\')) {
        Remove-Item -LiteralPath $temp.FullName -Force -Recurse
    }
}
