# Run from PowerShell after a Release build. Optional -ModelDirectory contains df.dll and the ONNX archive.
param([string]$ModelDirectory)
$ErrorActionPreference='Stop'
Push-Location (Split-Path $PSScriptRoot)
try {
    $cmake=(Select-String '^CMAKE_COMMAND:INTERNAL=' build/CMakeCache.txt).Line.Split('=')[1]
    $generator=(Select-String '^CMAKE_GENERATOR:INTERNAL=' build/CMakeCache.txt).Line.Split('=')[1]
    New-Item -ItemType Directory -Force build/dspqa | Out-Null
    @"
cmake_minimum_required(VERSION 3.22)
project(VocalPrepQA LANGUAGES CXX)
add_executable(VocalPrepQA ../../tests/VocalPrepTests.cpp)
target_compile_features(VocalPrepQA PRIVATE cxx_std_17)
target_compile_definitions(VocalPrepQA PRIVATE JUCE_GLOBAL_MODULE_SETTINGS_INCLUDED=1 JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_STANDALONE_APPLICATION=0)
target_include_directories(VocalPrepQA PRIVATE ../../JUCE/modules)
target_compile_options(VocalPrepQA PRIVATE /utf-8)
target_link_libraries(VocalPrepQA PRIVATE "`${CMAKE_CURRENT_SOURCE_DIR}/../VocalPrep_artefacts/Release/VocalPrep_SharedCode.lib")
"@ | Set-Content build/dspqa/CMakeLists.txt
    & $cmake -S build/dspqa -B build/dspqa/bin -G $generator -A x64
    if($LASTEXITCODE){throw "QA configure failed"}
    & $cmake --build build/dspqa/bin --config Release --parallel 1 -- /nr:false
    if($LASTEXITCODE){throw "QA build failed"}
    if($ModelDirectory){
        Copy-Item -LiteralPath "$ModelDirectory/df.dll","$ModelDirectory/DeepFilterNet3_onnx.tar.gz" -Destination build/dspqa/bin/Release
    }
    & .\build\dspqa\bin\Release\VocalPrepQA.exe
    if($LASTEXITCODE){throw "VocalPrep DSP checks failed"}
} finally {
    Pop-Location
}
