if(NOT DEFINED WORKFLOW OR NOT EXISTS "${WORKFLOW}")
  message(FATAL_ERROR "WORKFLOW must point to windows-release.yml")
endif()

file(READ "${WORKFLOW}" workflow_source)

foreach(required_guard IN ITEMS
    "- name: Install pinned Inno Setup"
    "id: inno"
    "$version = '6.7.3'"
    "https://github.com/jrsoftware/issrc/releases/download/is-6_7_3/innosetup-6.7.3.exe"
    "9C73C3BAE7ED48D44112A0F48E66742C00090BDB5BEF71D9D3C056C66E97B732"
    "Get-FileHash -LiteralPath $downloadPath -Algorithm SHA256"
    ".Hash -ne $expectedSha256"
    "Get-AuthenticodeSignature -LiteralPath $downloadPath"
    "[Management.Automation.SignatureStatus]::Valid"
    "'Pyrsys B.V.'"
    "$signature.TimeStamperCertificate"
    "Compiler engine version: Inno Setup"
    "$compilerVersionMatch.Groups[1].Value -ne $version"
    "'Output=no'"
    "$probe | & $iscc '-'"
    "'/CURRENTUSER'"
    "-WindowStyle Hidden"
    "Join-Path $env:RUNNER_TEMP"
    [=[-IsccPath '${{ steps.inno.outputs.iscc }}']=])
  string(FIND "${workflow_source}" "${required_guard}" guard_position)
  if(guard_position LESS 0)
    message(FATAL_ERROR "Windows CI must provision and explicitly use the verified compiler: ${required_guard}")
  endif()
endforeach()

foreach(verification IN ITEMS "Get-FileHash" "Get-AuthenticodeSignature")
  string(FIND "${workflow_source}" "${verification}" verification_position)
  string(FIND "${workflow_source}" "Start-Process -FilePath $downloadPath" execution_position)
  if(execution_position LESS 0 OR verification_position GREATER execution_position)
    message(FATAL_ERROR "Windows CI must verify the Inno download before executing it")
  endif()
endforeach()

string(FIND "${workflow_source}" "choco install innosetup" unpinned_install)
if(NOT unpinned_install LESS 0)
  message(FATAL_ERROR "Windows CI must not fall back to an unpinned Inno Setup package")
endif()

string(FIND "${workflow_source}" "- name: Install pinned Inno Setup" install_step)
string(FIND "${workflow_source}" "- name: Build installer" build_step)
if(build_step LESS 0)
  message(FATAL_ERROR "The Windows release workflow is missing the installer build step")
endif()

if(install_step GREATER build_step)
  message(FATAL_ERROR "Inno Setup must be installed before the installer build step")
endif()

message(STATUS "Windows release workflow verifies pinned Inno Setup before packaging")

# A public tag must never reintroduce the obsolete, incomplete signing path.
foreach(forbidden IN ITEMS "signpath" "SIGNPATH_" "signed-release" "unsigned-beta" "secrets.")
  string(FIND "${workflow_source}" "${forbidden}" found)
  if(NOT found LESS 0)
    message(FATAL_ERROR "Windows CI may build unsigned development packages only: ${forbidden}")
  endif()
endforeach()

string(REGEX MATCHALL "uses: actions/upload-artifact@" artifact_uploads "${workflow_source}")
list(LENGTH artifact_uploads upload_count)
if(NOT upload_count EQUAL 1)
  message(FATAL_ERROR "Windows CI must have exactly one artifact upload, for development builds")
endif()

set(expected_upload [=[- name: Upload unsigned development installer
        if: github.ref_type != 'tag'
        uses: actions/upload-artifact@]=])
string(FIND "${workflow_source}" "${expected_upload}" guarded_upload)
string(FIND "${workflow_source}" "Windows-x64-unsigned-development" dev_label)
if(guarded_upload LESS 0 OR dev_label LESS 0)
  message(FATAL_ERROR "Development artifacts must be explicitly unsigned and excluded on version tags")
endif()

message(STATUS "Windows CI does not publish an installer from a version tag")
