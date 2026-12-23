$ErrorActionPreference = 'Stop'
Set-Location -LiteralPath $PSScriptRoot
docker info --format '{{.ServerVersion}}'
if ($LASTEXITCODE) { throw 'Start Docker Desktop in Linux containers mode and retry.' }
$project = 'gamenet-check-' + [guid]::NewGuid().ToString('N')
$options = @('compose','-p',$project,'-f','compose.verify.yaml')
docker @options config --quiet
if ($LASTEXITCODE) { throw 'Invalid Compose config' }
try {
    docker @options up --build --abort-on-container-exit --exit-code-from verify
    if ($LASTEXITCODE) { throw 'GameNet integration failed. Check the first error above.' }
} finally {
    docker @options down --volumes
    if ($LASTEXITCODE) { Write-Warning "Cleanup failed for $project" }
}
