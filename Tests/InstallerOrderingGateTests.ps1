param(
    [string]$WorkflowPath = (Join-Path $PSScriptRoot '../.github/workflows/windows.yml')
)

$ErrorActionPreference = 'Stop'
$workflowText = Get-Content -LiteralPath $WorkflowPath -Raw
$gateMatch = [regex]::Match(
    $workflowText,
    '(?ms)^          \$installerScript = Get-Content.*?(?=^          \$requiredRuntimeFiles =)'
)
if (-not $gateMatch.Success) {
    throw 'Could not extract the installer ordering gate from the workflow.'
}

# Remove the YAML block indentation, then execute the workflow's real gate.
$gateText = [regex]::Replace($gateMatch.Value, '(?m)^          ', '')
$tokens = $null
$parseErrors = $null
[void][System.Management.Automation.Language.Parser]::ParseInput(
    $gateText,
    [ref]$tokens,
    [ref]$parseErrors
)
if ($parseErrors.Count -gt 0) {
    throw "Installer ordering gate does not parse: $($parseErrors.Message -join '; ')"
}
$gate = [scriptblock]::Create($gateText)

function Test-InstallerOrderingFixture {
    param(
        [string]$Name,
        [bool]$ExpectAccepted,
        [object[]]$ExpectedLines,
        [object[]]$ScriptLines,
        [string]$ExpectedError
    )

    $openMutexLine = $null
    $taskkillLine = $null
    $copyLine = $null
    $accepted = $true
    $gateError = $null
    $caseRoot = Join-Path ([IO.Path]::GetTempPath()) "apd-installer-gate-$([guid]::NewGuid().ToString('N'))"
    $projectScript = Join-Path $caseRoot 'Build/Release/Installer/_CPack_Packages/win64/NSIS/project.nsi'

    try {
        [void](New-Item -ItemType Directory -Path (Split-Path -Parent $projectScript) -Force)
        if ($null -ne $ScriptLines) {
            Set-Content -LiteralPath $projectScript -Value $ScriptLines -Encoding UTF8
        }
        else {
            $fixturePath = Join-Path $PSScriptRoot "Fixtures/InstallerOrdering/$Name.nsi"
            Copy-Item -LiteralPath $fixturePath -Destination $projectScript
        }
        Push-Location -LiteralPath $caseRoot
        try {
            . $gate
        }
        catch {
            $accepted = $false
            $gateError = $_.Exception.Message
        }
        finally {
            Pop-Location
        }
    }
    finally {
        Remove-Item -LiteralPath $caseRoot -Recurse -Force -ErrorAction SilentlyContinue
    }

    if ($accepted -ne $ExpectAccepted) {
        throw "$Name expected accepted=$ExpectAccepted, got accepted=$accepted. $gateError"
    }
    if ($ExpectedError -and $gateError -notlike "*$ExpectedError*") {
        throw "$Name rejected for an unexpected reason: $gateError"
    }

    $actualLines = @($openMutexLine, $taskkillLine, $copyLine)
    for ($index = 0; $index -lt $ExpectedLines.Count; $index++) {
        if ($actualLines[$index] -ne $ExpectedLines[$index]) {
            throw "$Name expected line $($ExpectedLines[$index]) at index $index, got $($actualLines[$index])."
        }
    }
}

$projectRoot = Split-Path -Parent $PSScriptRoot
$productionScriptLines = @(
    (Get-Content -LiteralPath (Join-Path $projectRoot 'CMake/InstallerCloseRunningApp.nsh.in') |
        ForEach-Object { $_.Replace('@PROJECT_NAME@', 'AirPodsWindows') })
    (Get-Content -LiteralPath (Join-Path $projectRoot 'CMake/InstallerMigration.nsh.in'))
    'File /r runtime'
    ''
    'Section "Uninstall"'
    (Get-Content -LiteralPath (Join-Path $projectRoot 'CMake/InstallerUninstallUserData.nsh.in'))
    'SectionEnd'
)

$missingLongPath = @($productionScriptLines |
    Where-Object { $_ -notmatch '^\s*System::Call .*GetLongPathName' })
$missingRootCheck = @($productionScriptLines |
    Where-Object { $_ -notmatch '^\s*System::Call .*PathIsRoot' })
$validationBypass = [System.Collections.Generic.List[string]]::new()
$parentRewrite = [System.Collections.Generic.List[string]]::new()
$cleanupAfterCopy = [System.Collections.Generic.List[string]]::new()
$copyInserted = $false
foreach ($line in $productionScriptLines) {
    if ($line -match '^\s*File\s+/r\s+') {
        continue
    }
    $validationBypass.Add($line)
    $parentRewrite.Add($line)
    $cleanupAfterCopy.Add($line)
    if ($line -match '^\s*StrCmp\s+\$R6\s+\$PROGRAMFILES\s+') {
        $validationBypass.Add('Goto apd_ask_remove')
    }
    if ($line -match '^\s*ExecWait\s+') {
        $parentRewrite.Insert($parentRewrite.Count - 1, 'StrCpy $R6 "C:\"')
        $cleanupAfterCopy.Add('File /r runtime')
        $copyInserted = $true
    }
}
$validationBypass.Add('File /r runtime')
$parentRewrite.Add('File /r runtime')
if (-not $copyInserted) {
    throw 'Could not construct the cleanup-after-copy mutation.'
}
# Regression lock for the suffix register clobber: writing the path length back into $R5
# overwrites the "\Uninstall.exe" suffix before the comparison, so every real path aborts.
$suffixClobber = @($productionScriptLines | ForEach-Object {
    $line = $_
    if ($line -match '^\s*StrLen\s+\$R0\s+\$R3\s*$') {
        $line = 'StrLen $R5 $R3'
    }
    elseif ($line -match '^\s*IntCmp\s+\$R0\s+\$R4\s+') {
        $line = $line.Replace('$R0', '$R5')
    }
    $line
})
$missingDriveColon = @($productionScriptLines |
    Where-Object { $_ -notmatch '^\s*StrCmp\s+\$R7\s+":"\s+apd_invalid_uninstaller' })

$cases = @(
    @{ Name = 'valid'; ExpectAccepted = $true; ExpectedLines = @() }
    @{ Name = 'production-snippets'; ExpectAccepted = $true; ExpectedLines = @(); ScriptLines = $productionScriptLines }
    @{ Name = 'missing-long-path-normalization'; ExpectAccepted = $false; ExpectedLines = @(); ScriptLines = $missingLongPath; ExpectedError = 'canonicalize long paths' }
    @{ Name = 'missing-root-check'; ExpectAccepted = $false; ExpectedLines = @(); ScriptLines = $missingRootCheck; ExpectedError = 'non-root non-system parent' }
    @{ Name = 'validation-bypass'; ExpectAccepted = $false; ExpectedLines = @(); ScriptLines = $validationBypass; ExpectedError = 'validation bypasses' }
    @{ Name = 'parent-rewrite'; ExpectAccepted = $false; ExpectedLines = @(); ScriptLines = $parentRewrite; ExpectedError = 'parent rewrites' }
    @{ Name = 'cleanup-after-copy'; ExpectAccepted = $false; ExpectedLines = @(); ScriptLines = $cleanupAfterCopy; ExpectedError = 'must finish before the first File /r' }
    @{ Name = 'suffix-register-clobber'; ExpectAccepted = $false; ExpectedLines = @(); ScriptLines = $suffixClobber; ExpectedError = 'canonicalize long paths' }
    @{ Name = 'missing-drive-colon-check'; ExpectAccepted = $false; ExpectedLines = @(); ScriptLines = $missingDriveColon; ExpectedError = 'canonicalize long paths' }
    @{ Name = 'full-line-comments'; ExpectAccepted = $false; ExpectedLines = @($null, $null, 3) }
    @{ Name = 'block-comments'; ExpectAccepted = $false; ExpectedLines = @($null, $null, 5) }
    @{ Name = 'trailing-comments'; ExpectAccepted = $false; ExpectedLines = @($null, $null, 5) }
    @{ Name = 'after-copy'; ExpectAccepted = $false; ExpectedLines = @(7, 9, 5) }
    @{ Name = 'missing-user-data-cleanup'; ExpectAccepted = $false; ExpectedLines = @(2, 4, 6) }
    @{ Name = 'missing-roaming-cleanup'; ExpectAccepted = $false; ExpectedLines = @(2, 4, 6) }
    @{ Name = 'missing-migration-env'; ExpectAccepted = $false; ExpectedLines = @(2, 4, 6) }
    @{ Name = 'missing-user-shell-context'; ExpectAccepted = $false; ExpectedLines = @(2, 4, 6) }
    @{ Name = 'migration-guard-after-cleanup'; ExpectAccepted = $false; ExpectedLines = @(2, 4, 6) }
    @{ Name = 'missing-migration-failure-guard'; ExpectAccepted = $false; ExpectedLines = @(2, 4, 6) }
    @{ Name = 'context-restored-outside-uninstall'; ExpectAccepted = $false; ExpectedLines = @(2, 4, 6) }
)

$failures = @()
foreach ($case in $cases) {
    try {
        Test-InstallerOrderingFixture @case
        Write-Host "PASS $($case.Name)"
    }
    catch {
        $failures += $_.Exception.Message
        Write-Host "FAIL $($case.Name): $($_.Exception.Message)"
    }
}

if ($failures.Count -gt 0) {
    throw "Installer ordering fixtures failed: $($failures.Count)/$($cases.Count)."
}
Write-Host "Fixtures: $($cases.Count)/$($cases.Count) passed"
