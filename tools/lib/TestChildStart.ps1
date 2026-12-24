# What a tools test's child runs first (tools/lib/TestChild.psm1, roadmap T297): it writes the mark
# that says PowerShell got as far as running a script, then becomes the script it was started for.
# The mark is a file and not a line of output, so the child's output is the script's own.
#
# The script is dot-sourced because `pwsh -File` runs a script that way, in the global scope; it reads
# its own $PSScriptRoot, its arguments bind as they do under -File, and its `exit` comes back here as
# $LASTEXITCODE with $? false for any code but 0. A script that runs to its end exits 0 whatever its
# last program returned, as under -File. The names are long because the script can see them.
$engineTestChildMark = $env:ENGINE_TEST_CHILD_MARK
$engineTestChildScript = $env:ENGINE_TEST_CHILD_SCRIPT
# What the script starts is not this test's child.
$env:ENGINE_TEST_CHILD_MARK = $null
$env:ENGINE_TEST_CHILD_SCRIPT = $null
# Not Test-Path, which costs every start the load of a module.
if (-not [System.IO.File]::Exists($engineTestChildScript)) {
  [Console]::Error.WriteLine("test child: there is no script at '$engineTestChildScript'")
  exit 64
}
# With no mark the script would run and be told as never run, so it is not started.
try { [System.IO.File]::WriteAllText($engineTestChildMark, "$PID") } catch {
  [Console]::Error.WriteLine("test child: the mark could not be written, so the script was not started: $($_.Exception.GetBaseException().Message)")
  exit 73
}
. $engineTestChildScript @args
if ($?) { exit 0 }
if ($LASTEXITCODE) { exit $LASTEXITCODE }
exit 1
