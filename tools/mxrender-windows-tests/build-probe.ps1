param(
    [Parameter(Mandatory)] [string] $SmokeBuild,
    [Parameter(Mandatory)] [string] $Output,
    [string] $Source = (Resolve-Path "$PSScriptRoot/../..").Path,
    [switch] $ReuseObjects,
    [ValidateSet('wgl-binding', 'wgl-renderer', 'd3d11-recovery', 'smoke')]
    [string] $Probe = 'wgl-binding',
    [string] $Mode,
    [string] $QtRoot
)

$ErrorActionPreference = 'Stop'
$SmokeBuild = (Resolve-Path -LiteralPath $SmokeBuild).Path
$Output = (New-Item -ItemType Directory -Force -Path $Output).FullName
$snapshot = Join-Path $Output 'snapshot'
New-Item -ItemType Directory -Force -Path $snapshot | Out-Null
Copy-Item -LiteralPath "$Source/src", "$Source/include" -Destination $snapshot -Recurse -Force

$build = Get-Content -Raw -LiteralPath "$SmokeBuild/compile.cmd"
$build = $build.Replace($SmokeBuild, $Output)
$lines = $build -split '\r?\n'
$compile = $lines | Where-Object { $_ -match '^cl.*glcontext_wgl.cpp.obj' -and $_ -notmatch '/link' }
$link = $lines | Where-Object { $_ -match '^cl.*wgl-multiwindow.exe.*/link' }
$fixture = Join-Path $PSScriptRoot "$Probe.cpp"
$link = $link -replace '^cl .+? /link', ('cl /nologo "' + "$Output/$Probe.obj" + '" /Fe:"' + "$Output/$Probe.exe" + '" /link')
$probeCompile = $compile -replace '/Fo:.*$', ('/I"' + "$snapshot/src" + '" /Fo:"' + "$Output/$Probe.obj" + '" "' + $fixture + '"')
if ($QtRoot) {
    if ($Probe -notin 'd3d11-recovery', 'wgl-renderer') {
        throw 'The selected probe does not use Qt.'
    }
    $QtRoot = (Resolve-Path -LiteralPath $QtRoot).Path
    $probeCompile = $probeCompile + " /DMXR_PROBE_QT /D_HAS_DEPRECATED_RESULT_OF=1 /I`"$QtRoot/include`" /I`"$QtRoot/include/QtWidgets`" /I`"$QtRoot/include/QtCore`" /I`"$QtRoot/include/QtGui`""
    $link = $link + " /LIBPATH:`"$QtRoot/lib`" Qt5Core.lib Qt5Gui.lib Qt5Widgets.lib"
}
$script = Join-Path $Output 'compile.cmd'
$buildSteps = $lines | Where-Object { $_ -and $_ -notmatch '^cl.*/link|^exit /b ' }
if ($ReuseObjects) {
    $buildSteps = $buildSteps | Where-Object { $_ -notmatch '^cl' }
}
if ($Probe -eq 'd3d11-recovery') {
    $d3dSource = "$snapshot/src/renderer_d3d11.cpp"
    $d3dText = Get-Content -Raw -LiteralPath $d3dSource
    $d3dText = $d3dText -replace '(namespace bgfx \{ namespace d3d11\r?\n\{)', ('$1' + "`n" + @'
    HRESULT probeGetData(ID3D11DeviceContext*, ID3D11Asynchronous*, void*, UINT, UINT);
    HRESULT probePresent(Dxgi::SwapChainI*, UINT, UINT);
    HRESULT probeCreateSwapChain(Dxgi&, IUnknown*, const SwapChainDesc&, Dxgi::SwapChainI**);
    HRESULT probeResizeBuffers(Dxgi&, Dxgi::SwapChainI*, const SwapChainDesc&);
    HRESULT probeScreenshotMap(ID3D11DeviceContext*, ID3D11Resource*, UINT, D3D11_MAP, UINT, D3D11_MAPPED_SUBRESOURCE*);
    HRESULT probeReadbackMap(ID3D11DeviceContext*, ID3D11Resource*, UINT, D3D11_MAP, UINT, D3D11_MAPPED_SUBRESOURCE*);
    HRESULT probeCreateVertexShader(ID3D11Device*, const void*, SIZE_T, ID3D11ClassLinkage*, ID3D11VertexShader**);
    HRESULT probeCreateBuffer(ID3D11Device*, const D3D11_BUFFER_DESC*, const D3D11_SUBRESOURCE_DATA*, ID3D11Buffer**);
    HRESULT probeCreateTexture2D(ID3D11Device*, const D3D11_TEXTURE2D_DESC*, const D3D11_SUBRESOURCE_DATA*, ID3D11Texture2D**);
    HRESULT probeCreateTextureSrv(ID3D11Device*, ID3D11Resource*, const D3D11_SHADER_RESOURCE_VIEW_DESC*, ID3D11ShaderResourceView**);
    void probeDraw(ID3D11DeviceContext*, UINT, UINT);
'@)
    $d3dText = $d3dText.Replace('deviceCtx->GetData(', 'probeGetData(deviceCtx, ').Replace('m_swapChain->Present(', 'probePresent(m_swapChain, ')
    $d3dText = $d3dText.Replace('s_renderD3D11->m_dxgi.createSwapChain(', 'probeCreateSwapChain(s_renderD3D11->m_dxgi, ')
    $d3dText = $d3dText.Replace('m_dxgi.createSwapChain(', 'probeCreateSwapChain(m_dxgi, ')
    $d3dText = $d3dText.Replace('m_dxgi.resizeBuffers(', 'probeResizeBuffers(m_dxgi, ')
    $d3dText = $d3dText.Replace('m_deviceCtx->Map(texture,', 'probeScreenshotMap(m_deviceCtx, texture,')
    $d3dText = $d3dText.Replace('m_deviceCtx->Map(texture.m_ptr,', 'probeReadbackMap(m_deviceCtx, texture.m_ptr,')
    $d3dText = $d3dText.Replace('s_renderD3D11->m_device->CreateVertexShader(', 'probeCreateVertexShader(s_renderD3D11->m_device, ')
    $d3dText = $d3dText -replace '\bdevice->CreateBuffer\(', 'probeCreateBuffer(device, '
    $d3dText = $d3dText.Replace('s_renderD3D11->m_device->CreateTexture2D(', 'probeCreateTexture2D(s_renderD3D11->m_device, ')
    $d3dText = $d3dText.Replace('m_device->CreateTexture2D(', 'probeCreateTexture2D(m_device, ')
    $d3dText = $d3dText.Replace('s_renderD3D11->m_device->CreateShaderResourceView(m_ptr, &srvd,', 'probeCreateTextureSrv(s_renderD3D11->m_device, m_ptr, &srvd,')
    $d3dText = $d3dText.Replace('deviceCtx->Draw(', 'probeDraw(deviceCtx, ')
    Set-Content -LiteralPath $d3dSource -Value $d3dText -Encoding UTF8
    $d3dCompile = $compile.Replace('glcontext_wgl.cpp', 'renderer_d3d11.cpp')
    $buildSteps = $buildSteps + @($d3dCompile, 'if errorlevel 1 exit /b %errorlevel%')
    $link = $link -replace '(/link )', ('$1"' + "$Output/renderer_d3d11.cpp.obj" + '" ')
} elseif ($Probe -in 'wgl-binding', 'wgl-renderer') {
    $wglSource = "$snapshot/src/glcontext_wgl.cpp"
    $wglText = Get-Content -Raw -LiteralPath $wglSource
    $wglText = $wglText -replace '\bSwapBuffers\(', 'probeSwapBuffers('
    $wglText = $wglText -replace '(namespace bgfx \{ namespace gl\r?\n\{)', ('$1' + "`n    BOOL probeSwapBuffers(HDC);")
    Set-Content -LiteralPath $wglSource -Value $wglText -Encoding UTF8
    if ($ReuseObjects) {
        $buildSteps = $buildSteps + @($compile, 'if errorlevel 1 exit /b %errorlevel%')
    }
} else {
    $smokeFixture = $lines | Where-Object { $_ -match '^cl.*wgl-smoke.exe.*/link' }
    Copy-Item -LiteralPath "$SmokeBuild/renderer-smoke.cpp" -Destination $Output
    $probeCompile = $compile.Replace('glcontext_wgl.cpp', 'renderer_d3d11.cpp')
    $link = $smokeFixture.Replace('wgl-smoke.exe', 'smoke.exe')
    $link = $link -replace '(/link )', ('$1"' + "$Output/renderer_d3d11.cpp.obj" + '" ')
    $buildSteps = $buildSteps + @($probeCompile, 'if errorlevel 1 exit /b %errorlevel%')
    $probeCompile = $lines | Where-Object { $_ -match '^cl.*wgl-multiwindow.exe.*/link' }
}
$buildSteps + @($probeCompile, 'if errorlevel 1 exit /b %errorlevel%', $link, 'exit /b %errorlevel%') |
    Set-Content -LiteralPath $script -Encoding ascii
cmd.exe /d /c $script *> (Join-Path $Output 'build.log')
if ($LASTEXITCODE -ne 0) {
    Get-Content -LiteralPath "$Output/build.log" -Tail 35
    exit 2
}
$probeExe = Join-Path $Output "$Probe.exe"
$log = Join-Path $Output $(if ($Mode) { "$Probe-$Mode.log" } else { "$Probe.log" })
Push-Location -LiteralPath $Output
$previousPath = $env:Path
$previousPlugins = $env:QT_PLUGIN_PATH
try {
    if ($QtRoot) {
        $env:Path = "$QtRoot/bin;$previousPath"
        $env:QT_PLUGIN_PATH = "$QtRoot/plugins"
    }
    if ($Mode) {
        & $probeExe $Mode *> $log
    } else {
        & $probeExe *> $log
    }
    $result = $LASTEXITCODE
} finally {
    $env:Path = $previousPath
    $env:QT_PLUGIN_PATH = $previousPlugins
    Pop-Location
}
Get-Content -LiteralPath $log -Tail 15
if ($result -eq 0 -and (Select-String -LiteralPath $log -Pattern 'MEMORY LEAK:' -Quiet)) {
    exit 9
}
exit $result
