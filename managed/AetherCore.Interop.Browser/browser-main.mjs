import {dotnet} from './_framework/dotnet.js';

try {
    const post = ['bloom', 'fxaa', 'tonemap', 'gtao_main', 'gtao_denoise', 'ssr', 'ssr_composite', 'dof', 'volumetric_fog', 'volumetric_composite'].map(name => 'post-' + name);
    const shaders = await Promise.all(['sprite', 'mesh', 'tiled_light_cull', 'hdr', 'light2d', 'occluder2d', 'billboard', 'ui_shapes_web', 'exposure', ...post].map(async name => {
        const response = await fetch(new URL(name + '.wgsl', import.meta.url));
        if (!response.ok) throw new Error('Browser ' + name + ' shader could not be loaded');
        return [name, new Uint8Array(await response.arrayBuffer())];
    }));
    // Native code uses JS exceptions, so it exports no Wasm exception tag.
    // Match Jiterpreter EH to that build while retaining JIT calls and traces.
    // .NET 10.0.9: src/mono/mono/utils/options-def.h (jiterpreter-wasm-eh-enabled).
    const runtime = await dotnet.withRuntimeOptions(['--no-jiterpreter-wasm-eh-enabled']).withModuleConfig({
        canvas:document.getElementById('canvas'),
        preRun:[module => {
            module.FS.mkdirTree('/assets');
            for (const [name, shader] of shaders) module.FS.writeFile('/assets/' + name + '.wgsl', shader);
        }]
    }).create();
    await runtime.runMain();
} catch (error) {
    aetherRuntime.status = 'failed';
    aetherRuntime.diagnostics.push({code:'BROWSER_CSHARP_STARTUP',message:String(error)});
}
