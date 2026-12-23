$ErrorActionPreference = 'Stop'
Set-Location (Split-Path $PSScriptRoot -Parent)
if (!(Get-Command cmake -ErrorAction SilentlyContinue)) {
    $locator = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
    $vs = & $locator -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
    $env:Path = "$vs\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin;$env:Path"
}
$action = $args[0]
$rest = @($args | Select-Object -Skip 1)
switch ($action) {
    'build' {
        cmake --preset windows
        if ($LASTEXITCODE) { exit $LASTEXITCODE }
        cmake --build --preset windows -- /nr:false
    }
    'test' { ctest --preset windows @rest }
    'server' { & .\build\Release\server.exe @rest }
    'client' { & .\build\Release\client.exe @rest }
    'bench' {
        python benchmarks/run.py build/Release/server.exe
        if ($LASTEXITCODE) { exit $LASTEXITCODE }
        & .\build\Release\locks.exe | Set-Content -Encoding ascii results/latest/locks.csv
        if ($LASTEXITCODE) { exit $LASTEXITCODE }
        python -c "import importlib.util,runpy; importlib.util.find_spec('matplotlib') and runpy.run_path('benchmarks/plot.py')"
    }
    'dashboard' { python dashboard/live.py @rest }
    'demo' { python tests/demo.py build/Release/server.exe }
    default { throw 'Choose build, test, server, client, bench, dashboard or demo' }
}
exit $LASTEXITCODE
