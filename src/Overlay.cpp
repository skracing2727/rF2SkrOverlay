// The frame: everything between the game's call to Present and the real one.
// All of it runs on the game's render thread, called from Hook.cpp.
//
// Order (PresentBody): pick the game view's swapchain, save the game's D3D
// state, poll keys and layout mode, let every box draw (they only queue
// triangles in g_renderer), upload and draw it all in EndFrame, put the
// game's state back. Boxes drawn later lie on top of earlier ones; text lies
// on top of all shapes of its layer (Renderer::BeginTopLayer).
//
// Also drawn from this file, because they have no module of their own: the
// radar, the performance line and the clock.
//
// A fault anywhere in here is caught in OnPresent. After three the HUD stays
// off until the game is restarted, and the game goes on without it.
#include "Overlay.h"
#include "Persist.h"
#include <Windows.h>
#include <malloc.h>
#include "Renderer.h"
#include "CarState.h"
#include "CarModel.h"
#include "PedalTrace.h"
#include "Shortcuts.h"
#include "CarLayout.h"
#include "CoverBox.h"
#include "FrameLatency.h"
#include "FrameRate.h"
#include "PerfStats.h"
#include "ReplayInfo.h"
#include "AmdGpuPower.h"
#include "GpuEngineUsage.h"
#include "GearDisplay.h"
#include "LapDelta.h"
#include "RelativeTiming.h"
#include "FuelTyrePanel.h"
#include "FuelSave.h"
#include "TyreSave.h"
#include "EngineTemps.h"
#include "BrakeTemps.h"
#include "Benchmark.h"
#include "FfbLevel.h"
#include "Conditions.h"
#include "BrakeCue.h"
#include "MiniSector.h"
#include "TyreTemps.h"
#include "FfbGraph.h"
#include "TrackMap.h"
#include "Profiler.h"
#include "ProximityHue.h"
#include "LayoutSpot.h"
#include "RealtimeState.h"
#include "InputLagEstimate.h"
#include "Config.h"
#include "Version.h"
#include "UpdateCheck.h"
#include "GForce.h"
#include "ButtonLog.h"
#include "LastLap.h"
#include "SessionMults.h"
#include "WearSpread.h"
#include "TrackAiw.h"
#include "Layout.h"
#include "SettingsBox.h"
#include "HoverHelp.h"
#include "Log.h"
#include "RenderThrottle.h"
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cctype>

namespace
{
    // rFactor2 has more than one swapchain (the CEF/Chromium UI layer creates its
    // own, and there is the actual game view). Caching a device from whichever one
    // presented first and then mixing it with another swapchain's back buffer is
    // invalid and will corrupt or crash the process -- so everything below is
    // re-derived per swapchain and rebuilt whenever the swapchain/device changes.
    IDXGISwapChain* g_boundSwapChain = nullptr;
    ID3D11Device* g_device = nullptr;
    ID3D11DeviceContext* g_context = nullptr;
    ID3D11RenderTargetView* g_rtv = nullptr;

    Renderer g_renderer;
    bool g_rendererReady = false;
    bool g_loggedFirstPresent = false;
    int g_faultCount = 0;
    bool g_permanentlyDisabled = false;

    // All radar tuning lives in g_radarConfig (Config.h/.cpp), loaded from
    // the plugin's INI next to the DLL. Most of it can also be changed in the
    // game, in the box's settings window (SettingsBox.cpp).

    // Element visibility is per-widget now (Ctrl+Shift+<letter>, see
    // Shortcuts.h). The old Ctrl+Tab Gray-code cycle that lived here
    // walked a fixed sequence of COMBINED states, which was already eight
    // steps for three toggles and does not extend to eleven elements.

    // Saved device state, so the game's rendering is left exactly as we found it.
    //
    // ONE global (g_stateBackup) with no destructor, on purpose (review F163):
    // after a fault, OnPresent's __except can still restore the game's state
    // from it. It used to be a local whose destructor only released the
    // objects, so the game went on with our pipeline bound.
    // Every Get call in SaveState adds a reference; RestoreState gives them
    // all back, so each SaveState needs exactly one RestoreState.
    //
    // The build uses /EHa (build.bat), so destructors of locals (lock guards)
    // do run when a __try handler catches an SEH fault. With /EHsc they are
    // not guaranteed to, and a lock could stay held (review F225).
    struct D3DStateBackup
    {
        UINT numViewports;
        D3D11_VIEWPORT viewports[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE];
        ID3D11RasterizerState* rasterState;
        ID3D11BlendState* blendState;
        FLOAT blendFactor[4];
        UINT sampleMask;
        ID3D11DepthStencilState* depthState;
        UINT stencilRef;
        ID3D11RenderTargetView* renderTargets[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT];
        ID3D11DepthStencilView* depthStencilView;
        ID3D11InputLayout* inputLayout;
        D3D11_PRIMITIVE_TOPOLOGY topology;
        ID3D11Buffer* vertexBuffer;
        UINT vertexStride;
        UINT vertexOffset;
        ID3D11VertexShader* vs;
        ID3D11PixelShader* ps;
        ID3D11GeometryShader* gs;
        // The renderer rebinds PS t0/s0 (glyph atlas) and relies on no
        // HS/DS being active, so those are saved too (review F164).
        ID3D11ShaderResourceView* psSrv0;
        ID3D11SamplerState* psSampler0;
        ID3D11HullShader* hs;
        ID3D11DomainShader* ds;
    };
    D3DStateBackup g_stateBackup;
    bool g_stateSaved = false;   // true between SaveState and RestoreState

    void SaveState(ID3D11DeviceContext* ctx, D3DStateBackup& s)
    {
        ZeroMemory(&s, sizeof(s));
        s.numViewports = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
        ctx->RSGetViewports(&s.numViewports, s.viewports);
        ctx->RSGetState(&s.rasterState);
        ctx->OMGetBlendState(&s.blendState, s.blendFactor, &s.sampleMask);
        ctx->OMGetDepthStencilState(&s.depthState, &s.stencilRef);
        ctx->OMGetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, s.renderTargets, &s.depthStencilView);
        ctx->IAGetInputLayout(&s.inputLayout);
        ctx->IAGetPrimitiveTopology(&s.topology);
        ctx->IAGetVertexBuffers(0, 1, &s.vertexBuffer, &s.vertexStride, &s.vertexOffset);
        ctx->VSGetShader(&s.vs, nullptr, nullptr);
        ctx->PSGetShader(&s.ps, nullptr, nullptr);
        ctx->GSGetShader(&s.gs, nullptr, nullptr);
        ctx->PSGetShaderResources(0, 1, &s.psSrv0);
        ctx->PSGetSamplers(0, 1, &s.psSampler0);
        ctx->HSGetShader(&s.hs, nullptr, nullptr);
        ctx->DSGetShader(&s.ds, nullptr, nullptr);
    }

    void RestoreState(ID3D11DeviceContext* ctx, D3DStateBackup& s)
    {
        ctx->RSSetViewports(s.numViewports, s.viewports);
        ctx->RSSetState(s.rasterState);
        ctx->OMSetBlendState(s.blendState, s.blendFactor, s.sampleMask);
        ctx->OMSetDepthStencilState(s.depthState, s.stencilRef);
        ctx->OMSetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, s.renderTargets, s.depthStencilView);
        ctx->IASetInputLayout(s.inputLayout);
        ctx->IASetPrimitiveTopology(s.topology);
        ctx->IASetVertexBuffers(0, 1, &s.vertexBuffer, &s.vertexStride, &s.vertexOffset);
        ctx->VSSetShader(s.vs, nullptr, 0);
        ctx->PSSetShader(s.ps, nullptr, 0);
        ctx->GSSetShader(s.gs, nullptr, 0);
        ctx->PSSetShaderResources(0, 1, &s.psSrv0);
        ctx->PSSetSamplers(0, 1, &s.psSampler0);
        ctx->HSSetShader(s.hs, nullptr, 0);
        ctx->DSSetShader(s.ds, nullptr, 0);

        // Nulled right after releasing: 's' is a global, and if this faults
        // half-way the handler in OnPresent may run it again. A pointer that
        // is already null cannot be released twice.
        if (s.rasterState) { s.rasterState->Release(); s.rasterState = nullptr; }
        if (s.blendState) { s.blendState->Release(); s.blendState = nullptr; }
        if (s.depthState) { s.depthState->Release(); s.depthState = nullptr; }
        for (UINT i = 0; i < D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT; ++i)
            if (s.renderTargets[i]) { s.renderTargets[i]->Release(); s.renderTargets[i] = nullptr; }
        if (s.depthStencilView) { s.depthStencilView->Release(); s.depthStencilView = nullptr; }
        if (s.inputLayout) { s.inputLayout->Release(); s.inputLayout = nullptr; }
        if (s.vertexBuffer) { s.vertexBuffer->Release(); s.vertexBuffer = nullptr; }
        if (s.vs) { s.vs->Release(); s.vs = nullptr; }
        if (s.ps) { s.ps->Release(); s.ps = nullptr; }
        if (s.gs) { s.gs->Release(); s.gs = nullptr; }
        if (s.psSrv0) { s.psSrv0->Release(); s.psSrv0 = nullptr; }
        if (s.psSampler0) { s.psSampler0->Release(); s.psSampler0 = nullptr; }
        if (s.hs) { s.hs->Release(); s.hs = nullptr; }
        if (s.ds) { s.ds->Release(); s.ds = nullptr; }
    }

    // Renderer::Init failure backoff (review F336): a failed Init costs
    // ~14 ms, so it is retried with a growing delay and given up after a
    // few tries on the same device, instead of on every frame.
    int g_initFailCount = 0;
    ULONGLONG g_initRetryAt = 0;
    ID3D11Device* g_initFailDevice = nullptr;   // compared only, never dereferenced
    const int kMaxInitTries = 5;

    void ReleaseBinding()
    {
        if (g_rendererReady)
        {
            g_renderer.Shutdown();
            g_rendererReady = false;
        }
        if (g_rtv) { g_rtv->Release(); g_rtv = nullptr; }
        Benchmark::ReleaseGpu();   // its queries belong to this device
        if (g_context) { g_context->Release(); g_context = nullptr; }
        if (g_device) { g_device->Release(); g_device = nullptr; }
        g_boundSwapChain = nullptr;
    }

    // Binds device/context/renderer for this swapchain.
    //
    // The render target view is NOT cached here, deliberately, though building
    // it costs a few microseconds a frame. (Not because of buffer rotation: in
    // D3D11 buffer 0 is always the current back buffer, flip model included.)
    // A view holds a reference on the back buffer, and the back buffer keeps
    // its swapchain alive: one held between frames would make the game's
    // ResizeBuffers1 (not hooked) fail, and would keep a released swapchain
    // alive behind the game's back -- with flip model, a window can't get a
    // new swapchain while the old one lives. Built and released per frame,
    // nothing of ours is ever held when the game touches its swapchain.
    bool BindTo(IDXGISwapChain* swapChain)
    {
        if (g_boundSwapChain == swapChain && g_rendererReady)
            return true;

        ID3D11Device* device = nullptr;
        if (FAILED(swapChain->GetDevice(__uuidof(ID3D11Device), reinterpret_cast<void**>(&device))) || !device)
        {
            ReleaseBinding();
            Log::Write("BindTo: swapchain %p is not a D3D11 device, skipping", swapChain);
            return false;
        }

        // Same device, different (or just resized) swapchain: everything the
        // renderer holds -- shaders, buffers, states, the glyph atlas --
        // belongs to the device, not to the swapchain, so it all stays valid.
        // Only the screen size changes, and BeginFrame takes that every frame.
        // This used to tear the renderer down and rebuild it, recompiling the
        // shaders and re-rasterizing the font: ~14 ms on the render thread on
        // every resize. (Holding our reference on g_device rules out a new
        // device that merely reuses the old one's address.)
        if (g_rendererReady && device == g_device)
        {
            device->Release();   // we already hold one
            g_boundSwapChain = swapChain;
            Log::Write("BindTo: rebound to swapchain %p (same device %p) -- renderer kept", swapChain, g_device);
            return true;
        }

        if (device == g_initFailDevice &&
            (g_initFailCount >= kMaxInitTries || GetTickCount64() < g_initRetryAt))
        {
            device->Release();
            return false;
        }

        ReleaseBinding();

        device->GetImmediateContext(&g_context);
        g_device = device;
        g_boundSwapChain = swapChain;

        g_renderer.SetFont(g_textFontConfig.font, g_textFontConfig.weight);
        if (!g_renderer.Init(g_device))
        {
            if (device != g_initFailDevice) { g_initFailDevice = device; g_initFailCount = 0; }
            ++g_initFailCount;
            g_initRetryAt = GetTickCount64() + 2000ULL * g_initFailCount;
            if (g_initFailCount >= kMaxInitTries)
                Log::Write("BindTo: Renderer::Init FAILED %d times -- giving up on this device", g_initFailCount);
            else
                Log::Write("BindTo: Renderer::Init FAILED (try %d) -- retrying later", g_initFailCount);
            ReleaseBinding();
            return false;
        }

        g_initFailCount = 0;
        g_initFailDevice = nullptr;
        g_rendererReady = true;
        PerfStats::Init(swapChain);
        Log::Write("BindTo: bound to swapchain %p (device %p) OK", swapChain, g_device);
        return true;
    }

    // Each car's box on the radar: its class's real footprint (matched once
    // per car on the scoring thread; the table and its sources are in
    // CarState.cpp), or the configured CarHalfWidthMeters/CarHalfLengthMeters/
    // CarCornerRadiusMeters box when nothing matched or
    // RadarConfig::useRealCarSize is off.
    void LookupCarFootprint(const RadarConfig& cfg, int footprint,
                            float& outHalfWidthM, float& outHalfLengthM, float& outCornerRadiusM)
    {
        outHalfWidthM = cfg.carHalfWidthM;
        outHalfLengthM = cfg.carHalfLengthM;
        outCornerRadiusM = cfg.carCornerRadiusM;
        CarFootprint fp;
        if (cfg.useRealCarSize && GetCarFootprint(footprint, fp))
        {
            outHalfWidthM = fp.halfWidthM;
            outHalfLengthM = fp.halfLengthM;
            outCornerRadiusM = fp.cornerRadiusM;
        }
        outHalfWidthM += cfg.footprintBufferMeters;
        outHalfLengthM += cfg.footprintBufferMeters;
    }

    // One car on the radar: its outline from its own 3D model
    // when that was read (CarModel), else the generic outline of its class at
    // the class size (halfWm/halfLm, buffer included); a rounded box when
    // outlines are off (at the model's size if known). The outline is drawn
    // as one quad per step along the car; the quads only share edges, so
    // the shade stays even at any alpha. Car x is across (+x = the car's
    // left), z along with the nose at -z, which is screen-up at rot 0 --
    // the same rotation AddFilledRoundedRect uses.
    void DrawRadarCar(const RadarConfig& cfg, float cx, float cy, float rot, float scale,
                      int model, int footprint, float halfWm, float halfLm, float cornerRm,
                      float r, float g, float b, float a)
    {
        const CarModel::Shape* s = cfg.useCarModel ? CarModel::Get(model) : nullptr;
        if (!cfg.carOutline)
        {
            if (s)
            {
                halfWm = s->halfWidth + cfg.footprintBufferMeters;
                halfLm = s->halfLength + cfg.footprintBufferMeters;
            }
            g_renderer.AddFilledRoundedRect(cx, cy, halfWm * scale, halfLm * scale, cornerRm * scale, rot, r, g, b, a);
            return;
        }
        CarModel::Shape generic;
        float buf = cfg.footprintBufferMeters;
        if (!s)
        {
            CarModel::Generic(cfg.useRealCarSize ? GetCarFootprintKind(footprint) : 0, halfWm, halfLm, generic);
            s = &generic;
            buf = 0.0f;                      // already in halfWm/halfLm
        }
        const float c = cosf(rot), sn = sinf(rot);
        auto P = [&](float x, float z, float& px, float& py)
        {
            const float lx = -x * scale, ly = z * scale;
            px = cx + lx * c - ly * sn;
            py = cy + lx * sn + ly * c;
        };
        const int n = CarModel::Shape::kStations;
        for (int j = 0; j + 1 < n; ++j)
        {
            const float z0 = s->z[j] - (j == 0 ? buf : 0.0f);
            const float z1 = s->z[j + 1] + (j + 2 == n ? buf : 0.0f);
            float qx[4], qy[4];
            P(s->xl[j] - buf, z0, qx[0], qy[0]);
            P(s->xr[j] + buf, z0, qx[1], qy[1]);
            P(s->xr[j + 1] + buf, z1, qx[2], qy[2]);
            P(s->xl[j + 1] - buf, z1, qx[3], qy[3]);
            g_renderer.AddFilledQuad(qx, qy, r, g, b, a);
        }
    }

    // The interpolated car positions, read once per frame and shared by the
    // radar and the side bars (they used to take a full read each, lock and
    // all). Read lazily, so a frame with neither drawn does not read at all.
    CarSnapshot g_frameCars;
    bool g_frameCarsRead = false;

    const CarSnapshot& FrameCars()
    {
        if (!g_frameCarsRead)
        {
            g_carState.Read(g_frameCars);
            g_frameCarsRead = true;
        }
        return g_frameCars;
    }

    // The radar: cars near the player, the player's nose pointing up. Drawn
    // every frame, no RenderThrottle: cars beside you move fast. Positions
    // and ranges are metres (centre to centre), angles radians. Draws nothing
    // at all when no car is in range.
    void DrawRadar(int screenWidth, int screenHeight)
    {
        if (!g_radarConfig.enabled)
            return;

        const CarSnapshot& snap = FrameCars();
        const CarPos* cars = snap.cars;
        const double playerHeading = snap.playerHeading;
        const bool hasPlayer = snap.hasPlayer;
        const int count = snap.count;

        if (count == 0 || !hasPlayer)
            return; // not on track -- draw nothing rather than covering menus

        // Locate the player entry for the position origin.
        const CarPos* player = nullptr;
        for (int i = 0; i < count; ++i)
        {
            if (cars[i].isPlayer)
            {
                player = &cars[i];
                break;
            }
        }
        if (!player)
            return;

        const RadarConfig& cfg = g_radarConfig;

        // Size and position derived from the actual screen, so this works at any
        // resolution rather than being hardcoded pixels.
        const float radarRadiusPx = (screenWidth * cfg.widthFraction) * 0.5f * cfg.scale;
        const float centerX = screenWidth * cfg.centerXFraction;
        const float centerY = screenHeight * cfg.centerYFraction;

        // Square grab box around the circular radar -- close enough, and the
        // radar is the largest panel on screen, so it loses any overlap
        // hit-test to whatever sits on top of it anyway.
        Layout::Register("Radar", "Radar", "CenterXFraction", "CenterYFraction",
                         &g_radarConfig.centerXFraction, &g_radarConfig.centerYFraction,
                         centerX, centerY, radarRadiusPx, radarRadiusPx,
                         &g_radarConfig.scale, "Scale");

        // Radar is scaled to the largest configured range so everything fits.
        const float worldRange = (cfg.rangeSideM > cfg.rangeForwardM)
            ? (cfg.rangeSideM > cfg.rangeRearM ? cfg.rangeSideM : cfg.rangeRearM)
            : (cfg.rangeForwardM > cfg.rangeRearM ? cfg.rangeForwardM : cfg.rangeRearM);

        const double cosH = cos(-playerHeading);
        const double sinH = sin(-playerHeading);
        const float scale = radarRadiusPx / worldRange;

        // First pass: work out which cars are actually in range, so the whole
        // radar can stay hidden when nothing is near.
        struct Blip { float x, y, rot, alpha; bool danger; float halfWm, halfLm, cornerRm; int model, footprint; };
        Blip blips[128];   // as many as CarSnapshot::kMaxCars; not checked below, so change both together
        int blipCount = 0;
        // Parked in the garage / pit box: no red blips or flash (review F129).
        const bool playerParked = player->inGarage || (player->inPits && player->speedMps < 1.0f);
        float strongestAlpha = 0.0f;

        // Diagnostic: dumps ground-truth numbers once a second so the icon
        // rotation formula can be checked against reality instead of
        // guessed at from a screenshot -- see RadarConfig::logOrientationDebug.
        static LARGE_INTEGER s_lastOrientationLog = {};
        static LARGE_INTEGER s_orientationLogFreq = {};
        bool logThisFrame = false;
        if (cfg.logOrientationDebug)
        {
            if (s_orientationLogFreq.QuadPart == 0)
                QueryPerformanceFrequency(&s_orientationLogFreq);
            LARGE_INTEGER now;
            QueryPerformanceCounter(&now);
            const double sinceLog = (s_lastOrientationLog.QuadPart == 0) ? 1.0e9
                : static_cast<double>(now.QuadPart - s_lastOrientationLog.QuadPart) / static_cast<double>(s_orientationLogFreq.QuadPart);
            if (sinceLog >= 1.0)
            {
                s_lastOrientationLog = now;
                logThisFrame = true;
                Log::Write("OrientDebug: player world pos=(%.1f,%.1f) heading=%.1fdeg",
                           player->x, player->z, playerHeading * 57.29577951308232);
            }
        }

        for (int i = 0; i < count; ++i)
        {
            if (cars[i].isPlayer)
                continue;
            // Garage cars are not on track (review F129). A negative lap
            // distance means the game has no real position for the car yet
            // (CrewChief review 2026-11-24).
            if (cars[i].inGarage || cars[i].lapDist < 0.0)
                continue;
            // A pit-lane car not moving with you is no threat: drawn faint,
            // never red, so the radar agrees with the side bars (review F129).
            const bool pitTraffic = cars[i].inPits && fabsf(cars[i].speedMps - player->speedMps) >= 8.0f;

            const double dx = cars[i].x - player->x;
            const double dz = cars[i].z - player->z;

            // Rotate world delta into player-forward-up radar space.
            const double relX = dx * cosH - dz * sinH;
            const double relZ = dx * sinH + dz * cosH;

            // Offsets in radar space (negated on both axes -- the first version
            // came out rotated 180 degrees, with cars ahead appearing behind).
            const double lateral = -relX;   // +ve = to the right on the radar
            const double forward = -relZ;   // +ve = ahead of the player

            // Elliptical range test. Equivalent to comparing the car's distance
            // against a limit that eases smoothly from the forward or rear
            // range to the side range ([Radar] settings), with no hard edges
            // in between.
            const double longRange = (forward >= 0.0) ? cfg.rangeForwardM : cfg.rangeRearM;
            const double nx = lateral / cfg.rangeSideM;
            const double nz = forward / longRange;

            // 0 at the player, 1 exactly on the range boundary.
            const double edgeDist = sqrt(nx * nx + nz * nz);
            if (edgeDist > 1.0)
                continue;

            // Fade over the outer band so cars ease in and out of view.
            double alpha = 1.0;
            if (edgeDist > cfg.fadeStartFraction)
            {
                const double t = (edgeDist - cfg.fadeStartFraction) / (1.0 - cfg.fadeStartFraction);
                alpha = 1.0 - t;
                // Smoothstep, so the fade eases at both ends rather than ramping
                // linearly and appearing to "start" abruptly.
                alpha = alpha * alpha * (3.0 - 2.0 * alpha);
            }
            if (alpha <= 0.004)
                continue;

            // Danger classification, in real centre-to-centre metres (not
            // screen-scaled, and not bumper gaps). Both axes must qualify.
            //
            // This is the SAME test ProximityHue.cpp applies for its side
            // indicator, off the same three config values, deliberately.
            // The bars add rules of their own (side offset, hold time,
            // closing speed, off in the pit lane), so a red blip without a
            // bar is possible.
            const bool inLongitudinalWindow =
                (forward <= cfg.dangerAheadM) && (forward >= -cfg.dangerBehindM);
            const bool lateralOverlap = fabs(lateral) <= cfg.dangerLateralM;

            blips[blipCount].x = centerX + static_cast<float>(lateral) * scale;
            blips[blipCount].y = centerY - static_cast<float>(forward) * scale;

            // Sign flip vs the plain "carHeading - playerHeading": per user
            // report, a car further into a corner than the player should
            // rotate MORE toward the corner, and a car not yet at the
            // corner should rotate the OTHER way -- that relative logic was
            // already right (it falls straight out of the subtraction), but
            // the reported behaviour was mirrored for BOTH front and back
            // at once, consistent with the render's rotation parameter
            // turning the opposite way on screen from what the raw angle
            // subtraction assumes. So the angle is player minus car.
            // Confirmed by the user after driving, 2026-09-02: do not turn
            // this sign round again.
            blips[blipCount].rot = static_cast<float>(playerHeading - cars[i].heading);
            blips[blipCount].alpha = static_cast<float>(pitTraffic ? alpha * 0.4 : alpha);
            bool danger = inLongitudinalWindow && lateralOverlap && !pitTraffic && !playerParked;
            // Same heading filter as the side bars (review F131): a moving
            // car more than ~75 degrees off your heading is oncoming or
            // crossing, not alongside.
            if (danger && cars[i].speedMps > 5.0f)
            {
                double dh = fmod(fabs(cars[i].heading - playerHeading), 6.283185307179586);
                if (dh > 3.141592653589793) dh = 6.283185307179586 - dh;
                if (dh > 1.309)
                    danger = false;
            }
            blips[blipCount].danger = danger;
            LookupCarFootprint(cfg, cars[i].footprint,
                               blips[blipCount].halfWm, blips[blipCount].halfLm, blips[blipCount].cornerRm);
            blips[blipCount].model = cars[i].model;
            blips[blipCount].footprint = cars[i].footprint;

            if (logThisFrame)
            {
                Log::Write("OrientDebug:   car world pos=(%.1f,%.1f) heading=%.1fdeg -> lateral=%.2f forward=%.2f rot=%.1fdeg",
                           cars[i].x, cars[i].z, cars[i].heading * 57.29577951308232,
                           lateral, forward, blips[blipCount].rot * 57.29577951308232);
            }
            if (blips[blipCount].alpha > strongestAlpha)
                strongestAlpha = blips[blipCount].alpha;
            ++blipCount;
        }

        // Nothing close by -> draw nothing at all (fully transparent).
        if (blipCount == 0)
            return;

        // No background disc, no ring -- just the cars, over a faint road
        // from the track's AI file: the band between the real road edges,
        // and the edges themselves (user, 2026-12-03). Same transform as the
        // blips; points beyond the radar's range are left out.
        if (cfg.showRoad)
        {
            const std::shared_ptr<const TrackAiw::Road> road = TrackAiw::CurrentRoad();
            if (road)
            {
                // Points from well past the range, faded out toward it (as the
                // blips are), so the road slides in instead of arriving 5 m at
                // a time at a hard edge (user, 2026-12-03).
                const double keep = worldRange * 1.5;
                auto fadeAt = [&](float sx, float sy)
                {
                    const float d = sqrtf((sx - centerX) * (sx - centerX) + (sy - centerY) * (sy - centerY)) / (scale * worldRange);
                    float f = (1.25f - d) / 0.45f;          // 1 inside 0.8 x range, 0 from 1.25 x
                    f = f < 0.0f ? 0.0f : (f > 1.0f ? 1.0f : f);
                    return f * f * (3.0f - 2.0f * f);
                };
                auto toScreen = [&](float wx, float wz, float& sx, float& sy)
                {
                    const double dx = wx - player->x, dz = wz - player->z;
                    const double relX = dx * cosH - dz * sinH, relZ = dx * sinH + dz * cosH;
                    sx = centerX + static_cast<float>(-relX) * scale;
                    sy = centerY - static_cast<float>(-relZ) * scale;
                };
                // s_l/s_r: the road's edges on screen (x, y pairs). s_c (the
                // middle line) and widthSum are left from the old band round
                // the AI line: still filled, no longer used.
                static std::vector<float> s_c, s_l, s_r, s_smooth;
                // The AIW has a point every 5 m, which the radar's zoom shows
                // as corners: each line is curved through its points
                // (Catmull-Rom, 6 steps a segment) before drawing.
                auto smooth = [&](std::vector<float>& v)
                {
                    const int n = static_cast<int>(v.size() / 2);
                    if (n < 3) return;
                    const int steps = 6;
                    s_smooth.clear();
                    auto at = [&](int i, int c) { i = i < 0 ? 0 : (i >= n ? n - 1 : i); return v[i * 2 + c]; };
                    for (int i = 0; i + 1 < n; ++i)
                        for (int k = 0; k < steps; ++k)
                        {
                            const float t = static_cast<float>(k) / steps, t2 = t * t, t3 = t2 * t;
                            for (int c = 0; c < 2; ++c)
                            {
                                const float p0 = at(i - 1, c), p1 = at(i, c), p2 = at(i + 1, c), p3 = at(i + 2, c);
                                s_smooth.push_back(0.5f * (2.0f * p1 + (p2 - p0) * t + (2.0f * p0 - 5.0f * p1 + 4.0f * p2 - p3) * t2
                                                           + (3.0f * p1 - p0 - 3.0f * p2 + p3) * t3));
                            }
                        }
                    s_smooth.push_back(v[(n - 1) * 2]);
                    s_smooth.push_back(v[(n - 1) * 2 + 1]);
                    v.swap(s_smooth);
                };
                auto flush = [&](float widthSum, int n)
                {
                    if (n >= 2)
                    {
                        smooth(s_l); smooth(s_r);
                        const int k = static_cast<int>(s_l.size() / 2);
                        const float alpha = strongestAlpha;
                        // The tarmac: exactly the area between the two edges,
                        // one quad per step (no overlaps, so the shade is even).
                        // It used to be a band round the AI line at the mean
                        // width, which missed the edges wherever the road is
                        // wider on one side (user screenshot, Spa, 2026-12-03).
                        const float edgeW = (std::max)(1.5f, radarRadiusPx * 0.012f);
                        for (int q = 0; q + 1 < k; ++q)
                        {
                            const float qx[4] = { s_l[q * 2], s_l[q * 2 + 2], s_r[q * 2 + 2], s_r[q * 2] };
                            const float qy[4] = { s_l[q * 2 + 1], s_l[q * 2 + 3], s_r[q * 2 + 3], s_r[q * 2 + 1] };
                            const float f = fadeAt((qx[0] + qx[1] + qx[2] + qx[3]) * 0.25f, (qy[0] + qy[1] + qy[2] + qy[3]) * 0.25f) * alpha;
                            if (f < 0.01f) continue;
                            g_renderer.AddFilledQuad(qx, qy, cfg.roadR, cfg.roadG, cfg.roadB, cfg.roadAlpha * f);
                            // Edges a segment at a time, each with its own fade.
                            const float fl = fadeAt((qx[0] + qx[1]) * 0.5f, (qy[0] + qy[1]) * 0.5f) * alpha;
                            const float fr = fadeAt((qx[2] + qx[3]) * 0.5f, (qy[2] + qy[3]) * 0.5f) * alpha;
                            g_renderer.AddLineSmooth(qx[0], qy[0], qx[1], qy[1], edgeW, cfg.roadR, cfg.roadG, cfg.roadB, cfg.roadEdgeAlpha * fl);
                            g_renderer.AddLineSmooth(qx[3], qy[3], qx[2], qy[2], edgeW, cfg.roadR, cfg.roadG, cfg.roadB, cfg.roadEdgeAlpha * fr);
                        }
                    }
                    s_c.clear(); s_l.clear(); s_r.clear();
                };
                for (const std::vector<TrackAiw::RoadPoint>* path : { &road->loop, &road->pit })
                {
                    const int n = static_cast<int>(path->size());
                    const bool closed = path == &road->loop;
                    float widthSum = 0.0f;
                    int run = 0;
                    // A closed loop is walked once round plus one point, so a run
                    // crossing the line is not cut in two (it is cut at the start
                    // instead, which is out of range unless you are on it).
                    for (int j = 0; j < n + (closed ? 1 : 0); ++j)
                    {
                        const TrackAiw::RoadPoint& p = (*path)[j % n];
                        const double dx = p.x - player->x, dz = p.z - player->z;
                        if (dx * dx + dz * dz > keep * keep) { flush(widthSum, run); widthSum = 0.0f; run = 0; continue; }
                        float sx, sy;
                        toScreen(p.x, p.z, sx, sy); s_c.push_back(sx); s_c.push_back(sy);
                        toScreen(p.lx, p.lz, sx, sy); s_l.push_back(sx); s_l.push_back(sy);
                        toScreen(p.rx, p.rz, sx, sy); s_r.push_back(sx); s_r.push_back(sy);
                        const float ex = p.rx - p.lx, ez = p.rz - p.lz;
                        widthSum += sqrtf(ex * ex + ez * ez);
                        ++run;
                    }
                    flush(widthSum, run);
                }
            }
        }

        bool anyDanger = false;
        for (int i = 0; i < blipCount; ++i)
        {
            if (blips[i].danger) { anyDanger = true; break; }
        }
        if (anyDanger && cfg.dangerFlashEnabled)
        {
            // Wall-clock pulse (not tied to telemetry ticks), same reasoning
            // as the gear display's blink -- it
            // keeps animating smoothly regardless of frame/update rate.
            static float s_flashPhase = 0.0f;
            static LARGE_INTEGER s_flashLastTime = {};
            static LARGE_INTEGER s_flashFreq = {};
            if (s_flashFreq.QuadPart == 0)
                QueryPerformanceFrequency(&s_flashFreq);

            LARGE_INTEGER now;
            QueryPerformanceCounter(&now);
            double dt = 0.0;
            if (s_flashLastTime.QuadPart != 0 && s_flashFreq.QuadPart != 0)
            {
                dt = static_cast<double>(now.QuadPart - s_flashLastTime.QuadPart) / static_cast<double>(s_flashFreq.QuadPart);
                if (dt < 0.0 || dt > 1.0) dt = 0.0;
            }
            s_flashLastTime = now;

            const double period = (cfg.dangerFlashPeriodSeconds > 0.05) ? cfg.dangerFlashPeriodSeconds : 0.05;
            s_flashPhase = fmodf(s_flashPhase + static_cast<float>(dt / period), 1.0f);

            // Smooth breathing pulse (0..1..0), not a hard on/off blink.
            const float pulse = 0.5f - 0.5f * cosf(s_flashPhase * 6.2831853f);
            const float flashAlpha = cfg.dangerFlashMaxAlpha * pulse;

            if (flashAlpha > 0.002f)
            {
                g_renderer.AddFilledCircle(centerX, centerY, radarRadiusPx,
                                           cfg.dangerFlashR, cfg.dangerFlashG, cfg.dangerFlashB, flashAlpha);
            }
        }

        // Other cars: yellow if clear ahead/behind, angled to match their real
        // heading, faded near the edge. Danger cars drawn in a second pass so
        // they land on top of any overlapping yellow one. Each blip carries
        // its OWN footprint (see LookupCarFootprint) rather than one size
        // shared by the whole grid.
        for (int i = 0; i < blipCount; ++i)
        {
            if (blips[i].danger) continue;
            DrawRadarCar(cfg, blips[i].x, blips[i].y, blips[i].rot, scale, blips[i].model, blips[i].footprint,
                         blips[i].halfWm, blips[i].halfLm, blips[i].cornerRm,
                         cfg.otherR, cfg.otherG, cfg.otherB, blips[i].alpha);
        }
        // Danger: inside the longitudinal window and laterally overlapping -- red.
        for (int i = 0; i < blipCount; ++i)
        {
            if (!blips[i].danger) continue;
            DrawRadarCar(cfg, blips[i].x, blips[i].y, blips[i].rot, scale, blips[i].model, blips[i].footprint,
                         blips[i].halfWm, blips[i].halfLm, blips[i].cornerRm,
                         cfg.dangerR, cfg.dangerG, cfg.dangerB, blips[i].alpha);
        }

        // Player: green, centred. Matches the nearest car's opacity so the
        // whole radar fades up and away as one, instead of the marker popping.
        float playerHalfWm, playerHalfLm, playerCornerRm;
        LookupCarFootprint(cfg, player->footprint,
                           playerHalfWm, playerHalfLm, playerCornerRm);
        DrawRadarCar(cfg, centerX, centerY, 0.0f, scale, player->model, player->footprint,
                     playerHalfWm, playerHalfLm, playerCornerRm,
                     cfg.playerR, cfg.playerG, cfg.playerB, strongestAlpha);
    }

    // Rounds to 'sigFigs' significant figures and formats with just enough
    // decimal places for that -- e.g. 8.34 -> "8.3", 12.7 -> "13", 0.85 -> "0.85".
    void FormatSigFigs(double value, int sigFigs, char* out, size_t outSize)
    {
        // Anything not finite, not positive, or too small to show at any
        // sensible precision is just "0". The smallness test is a CRASH
        // GUARD, not cosmetics: decimals below is derived from the value's
        // exponent, so a near-zero input (a smoothed value decaying toward
        // zero at the menu reaches 1e-20 and beyond) would ask for "%.21f"
        // and write far more than outSize. sprintf_s does not truncate on
        // overflow -- it invokes the invalid parameter handler, which by
        // default ends the process with nothing in the event log. This
        // happened (2026-09-01). Plugin.cpp now installs a handler that only
        // gives empty text (review F263).
        if (!std::isfinite(value) || value < 1e-4)
        {
            sprintf_s(out, outSize, "0");
            return;
        }
        const int exponent = static_cast<int>(std::floor(std::log10(value)));
        const double magnitude = std::pow(10.0, exponent - (sigFigs - 1));
        const double rounded = std::round(value / magnitude) * magnitude;
        // Recompute from the rounded value in case rounding bumped it up a
        // power of ten (e.g. 9.96 -> 10).
        const int roundedExponent = (rounded > 0.0) ? static_cast<int>(std::floor(std::log10(rounded))) : exponent;
        int decimals = sigFigs - 1 - roundedExponent;
        if (decimals < 0) decimals = 0;
        if (decimals > 6) decimals = 6;

        // Belt and braces: _TRUNCATE makes even an unforeseen oversized
        // result truncate rather than kill the game.
        _snprintf_s(out, outSize, _TRUNCATE, "%.*f", decimals, rounded);
    }

    // One "stat | stat | stat" row where each segment can carry its own
    // color (used by the replay size, which turns amber and red).
    // widthRef is a fixed worst-case string used ONLY to size/position this
    // segment's slot -- not displayed. Without it, the live text's own
    // varying length (one more digit) would shift every segment after it and
    // resize the whole box. Defaults to text itself when null.
    struct StatSegment { const char* text; float r, g, b; const char* widthRef = nullptr; };

    // Where the perf stats box was last drawn: centre X and bottom Y in
    // pixels, plus the screen it was drawn on (review F160).
    float g_perfDrawnCx = 0.0f, g_perfDrawnBottom = 0.0f;
    int g_perfScreenW = 0, g_perfScreenH = 0;

    // Drag hook for the perf stats: drops whatever alignment flag is pinning
    // the panel, so the position fractions (and therefore the drag) take
    // effect. Saved too (queued, written out of the car) -- otherwise the
    // panel would snap back to its aligned corner on the next restart,
    // silently undoing the drag.
    void ReleasePerfStatsAlignment()
    {
        FrameLatencyConfig& cfg = g_frameLatencyConfig;
        if (!cfg.alignBottomRightCorner && !cfg.alignTop && !cfg.alignRightToPedalTrace)
            return;
        // Put the free-floating fractions where the aligned box actually is,
        // so the grab doesn't jump to a stale position (review F160).
        if (g_perfScreenW > 0 && g_perfScreenH > 0)
        {
            cfg.cpuGpuPosXFraction = g_perfDrawnCx / g_perfScreenW;
            cfg.cpuGpuPosYFraction = g_perfDrawnBottom / g_perfScreenH;
            Config::WriteFloat("FrameLatency", "CpuGpuPosXFraction", cfg.cpuGpuPosXFraction);
            Config::WriteFloat("FrameLatency", "CpuGpuPosYFraction", cfg.cpuGpuPosYFraction);
        }
        cfg.alignBottomRightCorner = false;
        cfg.alignTop = false;
        cfg.alignRightToPedalTrace = false;
        Config::WriteBool("FrameLatency", "AlignBottomRightCorner", false);
        Config::WriteBool("FrameLatency", "AlignTop", false);
        Config::WriteBool("FrameLatency", "AlignRightToPedalTrace", false);
        Log::Write("Perf stats: alignment flags cleared -- panel is now free-floating");
    }

    // Draws one background box plus a single row of color-tagged segments
    // joined by " | ". boxBottomY is the background box's own outer bottom
    // edge (padding included) -- so setting it to screenHeight puts the box
    // flush against the bottom of the screen instead of the padding pushing
    // it upward from wherever the text started. boxX is either that same
    // edge's horizontal CENTRE, or its RIGHT edge when anchorRight is true
    // (used to line the box's right edge up with another widget's, e.g. the
    // pedal trace, rather than centering it independently). reserveRefs: see
    // below, the texts that decide the box's width.
    void DrawSegmentedStatLine(const FrameLatencyConfig& cfg, const StatSegment* segments, int count,
                                float boxX, float boxBottomY, float uiScale, bool anchorRight = false, bool alignTop = false,
                                bool registerForLayout = false,
                                const char* const* reserveRefs = nullptr, int reserveCount = 0)
    {
        if (count <= 0)
            return;
        // segs[] holds up to 16; clamped once so separators match what is
        // drawn (review F158 -- the replay warning used to be cut at 8).
        const int kMaxSegs = 16;
        if (count > kMaxSegs) count = kMaxSegs;

        const float textHeightPx = cfg.textHeightPx * uiScale;
        // Floored to a fraction of the text size itself rather than trusting
        // the configured pixel value alone -- tall glyphs (parentheses,
        // ascenders/descenders, "%") sit outside the plain
        // text-height box, and a small configured padding (or a bigger font
        // at a higher UI scale) previously clipped them against the edge of
        // the plate. This way the box is always big enough for what's
        // actually drawn, automatically, at any scale.
        const float configuredPaddingPx = cfg.bgPaddingPx * uiScale;
        const float autoPaddingPx = textHeightPx * 0.3f;
        const float bgPaddingPx = (configuredPaddingPx > autoPaddingPx) ? configuredPaddingPx : autoPaddingPx;
        const float bgCornerRadiusPx = cfg.bgCornerRadiusPx * uiScale;

        const char* kSep = " | ";
        const float sepW = g_renderer.MeasureText(kSep, textHeightPx);

        // Sized from each segment's fixed widthRef (falling back to its own
        // text when none is given), never from the live text directly --
        // see StatSegment's comment for why.
        float segW[kMaxSegs] = {};
        float totalW = 0.0f;
        for (int i = 0; i < count; ++i)
        {
            segW[i] = g_renderer.MeasureText(segments[i].widthRef ? segments[i].widthRef : segments[i].text, textHeightPx);
            totalW += segW[i];
            if (i + 1 < count) totalW += sepW;
        }

        // Registered at its biggest size (user, 2026-12-01): reserveRefs
        // lists the widthRef of every segment the INI has switched on, so
        // the layout box is as wide as the line can ever get, even while
        // some stats are not available yet.
        float reserveW = 0.0f;
        if (reserveCount > kMaxSegs) reserveCount = kMaxSegs;
        for (int i = 0; i < reserveCount; ++i)
        {
            reserveW += g_renderer.MeasureText(reserveRefs[i], textHeightPx);
            if (i + 1 < reserveCount) reserveW += sepW;
        }
        if (reserveW < totalW) reserveW = totalW;
        const float regHalfW = reserveW * 0.5f + bgPaddingPx;

        // The shaded part is always the whole box (user, 2026-12-14).
        const float halfW = regHalfW;
        const float halfH = textHeightPx * 0.5f + bgPaddingPx;
        const float boxCenterX = anchorRight ? (boxX - halfW) : boxX;
        const float regCenterX = anchorRight ? (boxX - regHalfW) : boxX;
        // Top-flush: the box's own TOP edge (centerY - halfH) touches y=0
        // exactly, regardless of boxBottomY -- the fraction-based
        // positioning this overrides only ever anchors the BOTTOM edge, so
        // it can't express "flush with the top" on its own.
        const float centerY = alignTop ? halfH : (boxBottomY - halfH);

        // Registered whichever alignment mode is in force. The three align
        // flags each OVERRIDE the position fractions, so a drag would be
        // silently undone next frame while one is set -- hence the drag hook
        // above, which turns them off (and persists that) the moment the
        // panel is grabbed. Flag and drag are two things fighting over one
        // position; grabbing it settles the argument in favour of the drag.
        if (registerForLayout)
        {
            g_perfDrawnCx = regCenterX;           // F160
            g_perfDrawnBottom = centerY + halfH;
            Layout::Register("Perf stats", "FrameLatency", "CpuGpuPosXFraction", "CpuGpuPosYFraction",
                             &g_frameLatencyConfig.cpuGpuPosXFraction, &g_frameLatencyConfig.cpuGpuPosYFraction,
                             regCenterX, centerY, regHalfW, halfH,
                             &g_frameLatencyConfig.scale, "Scale",
                             &ReleasePerfStatsAlignment);
        }

        if (cfg.bgEnabled)
        {
            g_renderer.AddFilledRoundedRect(boxCenterX, centerY, halfW, halfH, bgCornerRadiusPx, 0.0f,
                                            cfg.bgR, cfg.bgG, cfg.bgB, cfg.bgA);
        }

        // This line already sits on ONE box, and it is drawn as several
        // separate AddText calls (one per stat, plus the separators). The
        // renderer's per-string text plate would therefore stamp a differently
        // sized rectangle behind every one of them -- and since each segment
        // is laid out to a fixed widthRef rather than its live text, those
        // rectangles do not even line up with the columns, which reads as a
        // ragged row of mismatched grey boxes inside the real one. Suppress it
        // for the whole line and restore afterwards.
        const bool prevTextBg = g_renderer.TextBackgroundEnabled();
        g_renderer.SetTextBackground(false);

        const float textY = centerY - textHeightPx * 0.5f;
        float x = boxCenterX - totalW * 0.5f;
        for (int i = 0; i < count; ++i)
        {
            g_renderer.AddText(x, textY, segments[i].text, textHeightPx,
                               segments[i].r, segments[i].g, segments[i].b, 1.0f, Renderer::HAlign::Left);
            x += segW[i];
            if (i + 1 < count)
            {
                g_renderer.AddText(x, textY, kSep, textHeightPx, cfg.colorR, cfg.colorG, cfg.colorB, 1.0f, Renderer::HAlign::Left);
                x += sepW;
            }
        }

        g_renderer.SetTextBackground(prevTextBg);
    }

    // FPS, Display Latency, and Input Lag, joined into one horizontal line
    // ("stat | stat | stat"), centred along the bottom of the screen.
    //
    // The underlying values are smoothed every frame (see FrameRate.cpp /
    // FrameLatency.cpp), but the ON-SCREEN text only refreshes twice a
    // second -- fast enough to track
    // real changes, slow enough to read without flickering digit-to-digit.
    // Wall-clock time of day, top right. Styled to match the frametime stats
    // (same font colour and translucent plate) so the two read as one family
    // of "information about the machine, not the car".
    // When GitHub has a newer release (UpdateCheck.h): one message in the
    // shortcuts' message box, once per game start, the first time the
    // player is out of the car after the answer came in. Never while driving.
    void ShowUpdateNotice()
    {
        static bool s_shown = false;
        // Waits for any other message (e.g. the 6 s car-layout notice) to go,
        // so the two do not replace each other (review F303).
        if (s_shown || g_inRealtime.load(std::memory_order_relaxed) || Shortcuts::MessageShowing())
            return;
        char latest[32];
        if (!UpdateCheck::NewerAvailable(latest, sizeof(latest)))
            return;
        s_shown = true;
        char line[160];
        sprintf_s(line, "Plugin update available: %s (you have %s) - github.com/skracing2727/rF2SkrOverlay/releases",
                  latest, RF2RO_VERSION);
        Shortcuts::ShowMessage(line, 15.0);
    }

    void DrawClock(int screenWidth, int screenHeight)
    {
        const ClockConfig& cfg = g_clockConfig;
        if (!cfg.enabled)
            return;
        // Only while actually driving (between EnterRealtime/ExitRealtime) --
        // not in the menus, the session monitor, or spectating, and not even
        // in layout mode: that is used from the cockpit (see Layout.cpp),
        // and out of the car only the perf overlay stays up at all.
        if (!g_inRealtime.load(std::memory_order_relaxed))
            return;

        // Low tier (~5Hz) -- it's a clock, 1Hz would even suffice, but 5Hz
        // is cheap and keeps a shared rule with the rest of the Low tier.
        // Bypassed in layout mode so dragging/resizing stays smooth.
        static RenderThrottle s_throttle(0.2);
        if (!Layout::Active() && s_throttle.TryReplay(g_renderer))
            return;
        RenderThrottle::Capture throttleCapture(s_throttle, g_renderer);

        SYSTEMTIME lt;
        GetLocalTime(&lt);

        char buf[16];
        if (cfg.showSeconds)
            sprintf_s(buf, "%02d:%02d:%02d", lt.wHour, lt.wMinute, lt.wSecond);
        else
            sprintf_s(buf, "%02d:%02d", lt.wHour, lt.wMinute);

        // cfg.scale is the layout-mode corner-handle multiplier. Folded in
        // HERE rather than applied to the drawn box, so every pixel value
        // downstream scales with it in exact proportion.
        const float uiScale = static_cast<float>(screenHeight) / 2160.0f * cfg.scale;
        const float textPx = cfg.textHeightPx * uiScale;

        // posXFraction is the left edge, posYFraction the BOTTOM edge
        // (1.0 = the very bottom), so the glyph height comes off it here --
        // AddText takes the text's TOP y.
        {
            // Built upward from posYFraction the same way the text is, since
            // that fraction names the BOTTOM edge rather than a centre.
            // Registered at its biggest size (user, 2026-12-01): a fixed
            // template, not the live time, so the box never changes width.
            const float clockW = g_renderer.MeasureText(cfg.showSeconds ? "00:00:00" : "00:00", textPx);
            const float leftX = screenWidth * cfg.posXFraction;
            const float bottomY = screenHeight * cfg.posYFraction;
            Layout::Register("Clock", "Clock", "PosXFraction", "PosYFraction",
                             &g_clockConfig.posXFraction, &g_clockConfig.posYFraction,
                             leftX + clockW * 0.5f, bottomY - textPx * 0.5f,
                             clockW * 0.5f, textPx * 0.5f,
                             &g_clockConfig.scale, "Scale");
        }

        // Matches every other readout's grey plate now (this used to
        // suppress it to sit flush in the corner, but the user wants the
        // same legibility treatment here as everywhere else -- the plate's
        // own padding pushing it a few pixels off the exact corner is an
        // acceptable trade for that).
        g_renderer.AddText(screenWidth * cfg.posXFraction,
                           screenHeight * cfg.posYFraction - textPx,
                           buf, textPx, cfg.r, cfg.g, cfg.b, 1.0f, Renderer::HAlign::Left);
    }

    // The performance line: FPS, frame time, CPU/GPU ms, RAM, VRAM, GPU power
    // and the replay recording, joined into one row ("stat | stat | stat").
    //
    // The values themselves are smoothed every frame or polled on the stats
    // thread (FrameRate.cpp, FrameLatency.cpp, PerfStats.cpp); the ON-SCREEN
    // text only refreshes [Performance] UpdateHz times a second (2 by
    // default) -- fast enough to track real changes, slow enough to read
    // without flickering digit-to-digit. No RenderThrottle needed: between
    // refreshes the texts are kept in the statics below.
    void DrawPerfOverlay(int screenWidth, int screenHeight)
    {
        const FrameLatencyConfig& cfg = g_frameLatencyConfig;
        if (!cfg.enabled)
            return;

        static char s_fpsBuf[72] = "";
        static char s_frameBuf[32] = "";
        static char s_latencyBuf[40] = "";
        static char s_inputLagBuf[40] = "";
        static char s_fpsRangeBuf[56] = "";
        static char s_cpuBuf[32] = "";
        static char s_gpuBuf[32] = "";
        static char s_ramBuf[32] = "";
        static char s_vramBuf[64] = "";
        static char s_pluginRamBuf[32] = "";
        static char s_pcRamBuf[64] = "";
        static char s_replayBuf[48] = "";
        static bool s_haveReplay = false;
        static float s_replayR = 1.0f, s_replayG = 1.0f, s_replayB = 1.0f;
        static bool s_havePluginRam = false, s_havePcRam = false;
        static char s_gpuPowerBuf[32] = "";
        static bool s_haveFps = false, s_haveLatency = false;
        static bool s_haveInputLag = false;
        static bool s_haveFpsRange = false, s_haveCpu = false, s_haveGpu = false, s_haveRam = false, s_haveVram = false;
        static bool s_haveGpuPower = false;
        // Set below but shown nowhere: the "stable cap" text it belonged to
        // was taken out of the line.
        static bool s_fpsIsCapped = false;
        // Which width to reserve for Display Latency: the numeric case ("8.2 ms") and the
        // "(needs fullscreen)" fallback are wildly different lengths, and
        // reserving worst-case space for the rare fallback would leave a
        // large dead gap after the far more common short numeric text.
        static bool s_latencyIsFallback = false;
        static LARGE_INTEGER s_lastRefresh = {};
        static LARGE_INTEGER s_freq = {};

        if (s_freq.QuadPart == 0)
            QueryPerformanceFrequency(&s_freq);

        LARGE_INTEGER now;
        QueryPerformanceCounter(&now);
        const double sinceRefreshMs = (s_lastRefresh.QuadPart == 0) ? 1.0e9
            : static_cast<double>(now.QuadPart - s_lastRefresh.QuadPart) / static_cast<double>(s_freq.QuadPart) * 1000.0;

        const double refreshIntervalMs = 1000.0 / g_perfUpdateConfig.updateHz;
        if (sinceRefreshMs >= refreshIntervalMs)
        {
            double fps = 0.0, latencyMs = 0.0;
            const bool haveFps = cfg.showFps && FrameRate::GetFps(fps);
            const bool haveLatency = FrameLatency::GetLatencyMs(latencyMs);

            char valBuf[16];

            // Frame cap detection, fed at this same [Performance] UpdateHz
            // cadence (real-time-windowed internally, see FrameRate.cpp).
            // Nothing on screen uses the answer at the moment.
            double capFps = 0.0;
            bool isCapped = false;
            if (haveFps)
            {
                FrameRate::PollCapDetection(fps);
                isCapped = FrameRate::IsCapped(capFps);
            }

            s_haveFps = haveFps;
            if (haveFps)
            {
                sprintf_s(s_fpsBuf, "FPS %.0f", fps);
                sprintf_s(s_frameBuf, "Frame %.1f ms", 1000.0 / fps);
                s_fpsIsCapped = isCapped;
            }

            // "Display latency" -- the real name for what GetFrameStatistics
            // reports (Present() call to actual scan-out), distinct from a
            // plain frame time and from CapFrameX/PresentMon's own figures.
            //
            // Above 100ms something is already badly wrong (a stall, a load,
            // focus loss) -- showing the exact spiky number just adds noise,
            // so it's capped to ">100" instead.
            s_haveLatency = haveLatency;
            if (haveLatency)
            {
                s_latencyIsFallback = false;
                if (latencyMs > 100.0)
                    sprintf_s(s_latencyBuf, "Display Latency >100 ms");
                else
                {
                    FormatSigFigs(latencyMs, 2, valBuf, sizeof(valBuf));
                    sprintf_s(s_latencyBuf, "Display Latency %s ms", valBuf);
                }
            }
            else if (FrameLatency::GetUnavailableReason() == FrameLatency::UnavailableReason::NotFullscreen)
            {
                // DXGI only reports real frame statistics in EXCLUSIVE
                // fullscreen -- windowed and borderless both fail every call
                // (see FrameLatency.cpp for which HRESULT that actually is),
                // so flag that explicitly instead of just silently omitting
                // the stat (which reads as "broken" rather than "not
                // applicable here").
                s_latencyIsFallback = true;
                sprintf_s(s_latencyBuf, "Display Latency (needs fullscreen)");
                s_haveLatency = true;
            }

            // Input-lag estimate: needs Display Latency as its second term,
            // so it can only be shown once that's available.
            s_haveInputLag = cfg.showInputLagEstimate && haveLatency;
            if (s_haveInputLag)
            {
                double inputLagMs = 0.0;
                s_haveInputLag = InputLagEstimate::GetEstimateMs(latencyMs, inputLagMs);
                if (s_haveInputLag)
                {
                    FormatSigFigs(inputLagMs, 2, valBuf, sizeof(valBuf));
                    sprintf_s(s_inputLagBuf, "Input Lag (est) %s ms", valBuf);
                }
            }

            // Extra stats. The calls below only read the last values: RAM,
            // VRAM, GPU counters and AMD power are asked for on the stats
            // thread (PerfStats::StartPoller), because asking Windows or the
            // driver here cost about 6 ms at a time.

            char valBuf2[16], valBuf3[16];

            s_haveFpsRange = false;
            if (cfg.showFpsRange)
            {
                double minFps = 0.0, low1Fps = 0.0, maxFps = 0.0;
                if (FrameRate::GetFpsRange(minFps, low1Fps, maxFps))
                {
                    FormatSigFigs(minFps, 3, valBuf, sizeof(valBuf));
                    FormatSigFigs(low1Fps, 3, valBuf2, sizeof(valBuf2));
                    FormatSigFigs(maxFps, 3, valBuf3, sizeof(valBuf3));
                    sprintf_s(s_fpsRangeBuf, "FPS %s-%s (1%%low %s)", valBuf, valBuf3, valBuf2);
                    s_haveFpsRange = true;
                }
            }

            s_haveCpu = false;
            if (cfg.showCpuFrameTime)
            {
                double cpuMs = 0.0;
                if (PerfStats::GetCpuFrameTimeMs(cpuMs))
                {
                    sprintf_s(s_cpuBuf, "CPU %.1f ms", cpuMs);
                    s_haveCpu = true;
                }
            }

            s_haveGpu = false;
            if (cfg.showGpuFrameTime)
            {
                // Real GPU busy% (OS "GPU Engine" perf counters -- see
                // GpuEngineUsage.h) times the actual current frame period,
                // giving a busy-ms figure comparable to CapFrameX/Task
                // Manager's own GPU number -- NOT a D3D11 Present-to-Present
                // timestamp interval, which was tried here first and reads
                // high under a frame cap (includes GPU idle/pacing time).
                double gpuPercent = 0.0;
                double fpsForGpuMs = 0.0;
                if (FrameRate::GetFps(fpsForGpuMs) && fpsForGpuMs > 0.0 && GpuEngineUsage::GetBusyPercent(gpuPercent))
                {
                    const double framePeriodMs = 1000.0 / fpsForGpuMs;
                    const double gpuMs = (gpuPercent / 100.0) * framePeriodMs;
                    sprintf_s(s_gpuBuf, "GPU %.1f ms", gpuMs);
                    s_haveGpu = true;
                }
            }

            s_haveRam = false;
            if (cfg.showProcessRam)
            {
                double ramMB = 0.0;
                if (PerfStats::GetProcessRamMB(ramMB))
                {
                    FormatSigFigs(ramMB, 4, valBuf, sizeof(valBuf));
                    sprintf_s(s_ramBuf, "rF2 RAM %s MB", valBuf);
                    s_haveRam = true;
                }
            }

            s_haveVram = false;
            if (cfg.showVram)
            {
                double vramUsedMB = 0.0, vramBudgetMB = 0.0;
                double cardUsedMB = 0.0, cardTotalMB = 0.0;
                const bool haveGame = PerfStats::GetVramMB(vramUsedMB, vramBudgetMB);
                if (haveGame && PerfStats::GetCardVramMB(cardUsedMB, cardTotalMB))
                {
                    // Like RTSS: the whole card's use (every process), rF2's
                    // own share, and the card's size minus that use.
                    const double freeMB = cardTotalMB > cardUsedMB ? cardTotalMB - cardUsedMB : 0.0;
                    sprintf_s(s_vramBuf, "VRAM %.1f used, rF2 %.1f, %.1f free GB",
                              cardUsedMB / 1024.0, vramUsedMB / 1024.0, freeMB / 1024.0);
                    s_haveVram = true;
                }
                else if (haveGame)
                {
                    // No whole-card counter: rF2's use and what is left of
                    // the budget Windows gives it.
                    const double freeMB = vramBudgetMB > vramUsedMB ? vramBudgetMB - vramUsedMB : 0.0;
                    sprintf_s(s_vramBuf, "VRAM rF2 %.1f, %.1f free GB", vramUsedMB / 1024.0, freeMB / 1024.0);
                    s_haveVram = true;
                }
            }

            s_havePluginRam = false;
            if (cfg.showPluginRam)
            {
                double mb = 0.0;
                if (PerfStats::GetPluginRamMB(mb))
                {
                    sprintf_s(s_pluginRamBuf, "HUD RAM %.1f MB", mb);
                    s_havePluginRam = true;
                }
            }

            s_havePcRam = false;
            if (cfg.showPcRam)
            {
                double usedMB = 0.0, totalMB = 0.0;
                if (PerfStats::GetPcRamMB(usedMB, totalMB))
                {
                    // The whole PC's RAM in use, the game's share of it
                    // (its working set), and what is still free.
                    double gameMB = 0.0;
                    const bool haveGame = PerfStats::GetProcessRamMB(gameMB);
                    const double freeMB = totalMB > usedMB ? totalMB - usedMB : 0.0;
                    if (haveGame)
                        sprintf_s(s_pcRamBuf, "RAM %.1f used, rF2 %.1f, %.1f free GB",
                                  usedMB / 1024.0, gameMB / 1024.0, freeMB / 1024.0);
                    else
                        sprintf_s(s_pcRamBuf, "RAM %.1f used, %.1f free GB", usedMB / 1024.0, freeMB / 1024.0);
                    s_havePcRam = true;
                }
            }

            // The game's replay recording (ReplayInfo.h), polled on the
            // stats thread. Amber from 1.5 GB, red from 1.9 GB: a recording
            // file that reached 2 GB was seen to stop there and the session's
            // replay was never saved.
            s_haveReplay = false;
            if (cfg.showReplay)
            {
                const ReplayInfo::State rp = ReplayInfo::Get();
                if (rp.known)
                {
                    char fid[24];
                    const char* name = ReplayInfo::FidelityName(rp.fidelity);
                    if (name) sprintf_s(fid, "%s fidelity", name);
                    else if (rp.fidelity >= 0) sprintf_s(fid, "fidelity %d", rp.fidelity);
                    else strcpy_s(fid, "fidelity ?");
                    s_replayR = cfg.colorR; s_replayG = cfg.colorG; s_replayB = cfg.colorB;
                    if (!rp.recording)
                        strcpy_s(s_replayBuf, "Replay off");
                    else if (rp.toMemory)
                        sprintf_s(s_replayBuf, "Replay RAM, %s", fid);
                    else if (!rp.haveFile)
                        sprintf_s(s_replayBuf, "Replay disk, %s", fid);
                    else
                    {
                        const double gb = rp.fileMB / 1024.0;
                        if (gb >= 1.0) sprintf_s(s_replayBuf, "Replay disk %.2f GB, %s", gb, fid);
                        else sprintf_s(s_replayBuf, "Replay disk %.0f MB, %s", rp.fileMB, fid);
                        if (gb >= 1.9) { s_replayR = 1.0f; s_replayG = 0.25f; s_replayB = 0.2f; }
                        else if (gb >= 1.5) { s_replayR = 1.0f; s_replayG = 0.7f; s_replayB = 0.15f; }
                    }
                    s_haveReplay = true;
                }
            }

            s_haveGpuPower = false;
            if (cfg.showGpuPower)
            {
                double watts = 0.0;
                if (AmdGpuPower::GetPowerWatts(watts))
                {
                    FormatSigFigs(watts, 3, valBuf, sizeof(valBuf));
                    sprintf_s(s_gpuPowerBuf, "GPU %s W", valBuf);
                    s_haveGpuPower = true;
                }
            }

            s_lastRefresh = now;
        }

        if (!s_haveFps && !(s_haveLatency && cfg.showDisplayLatency) && !s_haveInputLag
            && !s_haveFpsRange && !s_haveCpu && !s_haveGpu && !s_haveRam && !s_haveVram && !s_haveGpuPower
            && !s_havePluginRam && !s_havePcRam && !s_haveReplay)
            return;

        // Each widthRef is the longest plausible real value for that segment
        // -- sized from these FIXED strings rather than the live text (see
        // StatSegment's comment), so the box's width and every segment's
        // position stay put whatever digits show this frame.
        StatSegment segs[16];   // one per stat below, with room to spare
        int segCount = 0;
        // Which stats appear is chosen in the INI ([FrameLatency] Show* keys),
        // in this fixed order. Each has a fixed-width slot (widthRef) so the
        // box never resizes or shifts as digits change.
        if (s_haveFps)
        {
            segs[segCount++] = { s_fpsBuf, cfg.colorR, cfg.colorG, cfg.colorB, "FPS 999" };
            if (cfg.showFrameTime)
                segs[segCount++] = { s_frameBuf, cfg.colorR, cfg.colorG, cfg.colorB, "Frame 99.9 ms" };
        }
        if (s_haveFpsRange) segs[segCount++] = { s_fpsRangeBuf, cfg.colorR, cfg.colorG, cfg.colorB, "FPS 999-999 (1%low 999)" };
        if (s_haveCpu) segs[segCount++] = { s_cpuBuf, cfg.colorR, cfg.colorG, cfg.colorB, "CPU 99.9 ms" };
        if (s_haveGpu) segs[segCount++] = { s_gpuBuf, cfg.colorR, cfg.colorG, cfg.colorB, "GPU 99.9 ms" };
        if (s_haveLatency && cfg.showDisplayLatency) segs[segCount++] = { s_latencyBuf, cfg.colorR, cfg.colorG, cfg.colorB,
            s_latencyIsFallback ? nullptr : "Display Latency >100 ms" };
        if (s_haveInputLag) segs[segCount++] = { s_inputLagBuf, cfg.colorR, cfg.colorG, cfg.colorB, "Input Lag (est) 99 ms" };
        if (s_havePluginRam) segs[segCount++] = { s_pluginRamBuf, cfg.colorR, cfg.colorG, cfg.colorB, "HUD RAM 999.9 MB" };
        if (s_haveRam) segs[segCount++] = { s_ramBuf, cfg.colorR, cfg.colorG, cfg.colorB, "rF2 RAM 99999 MB" };
        if (s_havePcRam) segs[segCount++] = { s_pcRamBuf, cfg.colorR, cfg.colorG, cfg.colorB, "RAM 99.9 used, rF2 99.9, 99.9 free GB" };
        if (s_haveVram) segs[segCount++] = { s_vramBuf, cfg.colorR, cfg.colorG, cfg.colorB, "VRAM 99.9 used, rF2 99.9, 99.9 free GB" };
        if (s_haveGpuPower) segs[segCount++] = { s_gpuPowerBuf, cfg.colorR, cfg.colorG, cfg.colorB, "GPU 999 W" };
        if (s_haveReplay) segs[segCount++] = { s_replayBuf, s_replayR, s_replayG, s_replayB, "Replay disk 9.99 GB, Medium fidelity" };

        // Registered at its biggest size (user, 2026-12-01): every segment
        // the INI enables, whether or not it has a value yet, at its widest
        // text (Display Latency's "(needs fullscreen)" fallback included).
        const char* reserve[16];
        int reserveCount = 0;
        if (cfg.showFps)
        {
            reserve[reserveCount++] = "FPS 999";
            if (cfg.showFrameTime) reserve[reserveCount++] = "Frame 99.9 ms";
        }
        if (cfg.showFpsRange) reserve[reserveCount++] = "FPS 999-999 (1%low 999)";
        if (cfg.showCpuFrameTime) reserve[reserveCount++] = "CPU 99.9 ms";
        if (cfg.showGpuFrameTime) reserve[reserveCount++] = "GPU 99.9 ms";
        if (cfg.showDisplayLatency) reserve[reserveCount++] = "Display Latency (needs fullscreen)";
        if (cfg.showInputLagEstimate && cfg.showDisplayLatency) reserve[reserveCount++] = "Input Lag (est) 99 ms";
        if (cfg.showPluginRam) reserve[reserveCount++] = "HUD RAM 999.9 MB";
        if (cfg.showProcessRam) reserve[reserveCount++] = "rF2 RAM 99999 MB";
        if (cfg.showPcRam) reserve[reserveCount++] = "RAM 99.9 used, rF2 99.9, 99.9 free GB";
        if (cfg.showVram) reserve[reserveCount++] = "VRAM 99.9 used, rF2 99.9, 99.9 free GB";
        if (cfg.showGpuPower) reserve[reserveCount++] = "GPU 999 W";
        if (cfg.showReplay) reserve[reserveCount++] = "Replay disk 9.99 GB, Medium fidelity";

        // cfg.scale is the layout-mode corner-handle multiplier. Folded in
        // HERE rather than applied to the drawn box, so every pixel value
        // downstream scales with it in exact proportion.
        const float uiScale = static_cast<float>(screenHeight) / 2160.0f * cfg.scale;
        g_perfScreenW = screenWidth;    // F160
        g_perfScreenH = screenHeight;
        if (cfg.alignBottomRightCorner)
        {
            // Flush against the screen's own bottom-right corner, padding
            // included.
            DrawSegmentedStatLine(cfg, segs, segCount, static_cast<float>(screenWidth), static_cast<float>(screenHeight), uiScale, true, false, true, reserve, reserveCount);
        }
        else if (cfg.alignTop)
        {
            // Flush against the top of the screen, horizontally centred.
            DrawSegmentedStatLine(cfg, segs, segCount, screenWidth * cfg.cpuGpuPosXFraction, 0.0f, uiScale, false, true, true, reserve, reserveCount);
        }
        else if (cfg.alignRightToPedalTrace)
        {
            // Same right-edge formula PedalTrace::Draw uses internally
            // (centerX + halfWidth) -- kept in sync here rather than having
            // PedalTrace expose it, since it's one line of arithmetic from
            // config already visible to this file.
            const PedalConfig& pedalCfg = g_pedalConfig;
            const float pedalRightEdgeX = screenWidth * pedalCfg.centerXFraction + screenWidth * pedalCfg.widthFraction * pedalCfg.scale * 0.5f;   // scaled like PedalTrace (F160)
            DrawSegmentedStatLine(cfg, segs, segCount, pedalRightEdgeX, screenHeight * cfg.cpuGpuPosYFraction, uiScale, true, false, true, reserve, reserveCount);
        }
        else
        {
            DrawSegmentedStatLine(cfg, segs, segCount,
                                 screenWidth * cfg.cpuGpuPosXFraction, screenHeight * cfg.cpuGpuPosYFraction, uiScale,
                                 false, false, true, reserve, reserveCount);
        }
    }

    // Per-panel vertex counts, logged every 30 s: which panel fills the
    // vertex buffer (the cost shows up as "Renderer upload" in the DLL-cost
    // panel, not under the panel that queued the geometry). 32 places, and 31
    // DRAWN boxes exist now: raise it (and the 32 in VertexTally) with the
    // next box. Log::Write also cuts the line at 512 bytes, so the last
    // boxes do not reach the log.
    const int kMaxPanelVerts = 64;
    struct PanelVertices { const char* name; size_t shape; size_t text; };
    PanelVertices g_panelVerts[kMaxPanelVerts];
    int g_panelVertCount = 0;

    struct VertexTally
    {
        const char* name;
        size_t shape0, text0;
        VertexTally(const char* n) : name(n), shape0(g_renderer.ShapeVertexCount()), text0(g_renderer.TextVertexCount()) {}
        ~VertexTally()
        {
            if (g_panelVertCount < kMaxPanelVerts)
                g_panelVerts[g_panelVertCount++] = { name, g_renderer.ShapeVertexCount() - shape0,
                                                     g_renderer.TextVertexCount() - text0 };
        }
    };

    void LogPanelVertices()
    {
        static ULONGLONG s_last = 0;
        const ULONGLONG nowMs = GetTickCount64();
        if (g_inRealtime && nowMs - s_last > 30000)
        {
            s_last = nowMs;
            // Several lines: one log line holds 512 bytes.
            char line[400];
            int len = 0;
            for (int i = 0; i < g_panelVertCount; ++i)
            {
                if (len == 0) len = sprintf_s(line, "Renderer: vertices by panel (shape/text):");
                len += sprintf_s(line + len, sizeof(line) - len, " %.40s %u/%u", g_panelVerts[i].name,
                                 static_cast<UINT>(g_panelVerts[i].shape), static_cast<UINT>(g_panelVerts[i].text));
                if (len > 320 || i == g_panelVertCount - 1)
                {
                    Log::Write("%s", line);
                    len = 0;
                }
            }
        }
        g_panelVertCount = 0;
    }

// Box-stats labels (user, 2026-11-24): per drawn box, how often it really
// rebuilds (a RenderThrottle replay does not count) and what it costs per
// frame, shown in the corner of the rectangles it registers with Layout.
namespace BoxStats
{
    const int kMax = 48;
    struct Entry { const char* name; unsigned frames, rebuilds; double ms; float shownHz, shownMs; bool drawnThisFrame; };
    Entry g_e[kMax] = {};
    int g_count = 0;
    LARGE_INTEGER g_freq = {}, g_windowStart = {};
    int Tag(const char* name)
    {
        for (int i = 0; i < g_count; ++i) if (strcmp(g_e[i].name, name) == 0) return i;
        if (g_count >= kMax) return -1;
        g_e[g_count].name = name;
        return g_count++;
    }
    struct Scope
    {
        int tag; LARGE_INTEGER t0; unsigned replays0;
        Layout::ContentScope content;   // layout mode's drag view
        explicit Scope(int t) : tag(t), replays0(RenderThrottleReplayCount()),
            content(g_renderer, t, t >= 0 && strcmp(g_e[t].name, "Mini-sectors") == 0)
        {
            if (g_freq.QuadPart == 0) QueryPerformanceFrequency(&g_freq);
            QueryPerformanceCounter(&t0);
            Layout::SetOwnerTag(tag);
        }
        ~Scope()
        {
            Layout::SetOwnerTag(-1);
            if (tag < 0) return;
            LARGE_INTEGER t1; QueryPerformanceCounter(&t1);
            Entry& e = g_e[tag];
            e.ms += static_cast<double>(t1.QuadPart - t0.QuadPart) * 1000.0 / static_cast<double>(g_freq.QuadPart);
            ++e.frames;
            if (RenderThrottleReplayCount() == replays0) ++e.rebuilds;
            e.drawnThisFrame = true;
        }
    };
    // Once a second: rates and averages for the labels.
    void Tick()
    {
        if (g_freq.QuadPart == 0) return;
        LARGE_INTEGER now; QueryPerformanceCounter(&now);
        if (g_windowStart.QuadPart == 0) { g_windowStart = now; return; }
        const double sec = static_cast<double>(now.QuadPart - g_windowStart.QuadPart) / static_cast<double>(g_freq.QuadPart);
        if (sec < 1.0) return;
        for (int i = 0; i < g_count; ++i)
        {
            Entry& e = g_e[i];
            e.shownHz = static_cast<float>(e.rebuilds / sec);
            e.shownMs = e.frames ? static_cast<float>(e.ms / e.frames) : 0.0f;
            e.frames = 0; e.rebuilds = 0; e.ms = 0.0;
        }
        g_windowStart = now;
    }
    void Draw(Renderer& r, int screenHeight)
    {
        Tick();
        const float px = 18.0f * static_cast<float>(screenHeight) / 2160.0f;
        const int n = Layout::RegisteredCount();
        for (int i = 0; i < n; ++i)
        {
            const int tag = Layout::OwnerTagOf(i);
            if (tag < 0 || tag >= g_count || !g_e[tag].drawnThisFrame) continue;
            const char* name; float cx, cy, hw, hh; bool seen;
            if (!Layout::GetRegistered(i, &name, &cx, &cy, &hw, &hh, &seen)) continue;
            char buf[48];
            sprintf_s(buf, "%.0f Hz  %.3f ms", g_e[tag].shownHz, g_e[tag].shownMs);
            const float w = r.MeasureText(buf, px);
            const float x1 = cx + hw, y0 = cy - hh;
            r.AddFilledRect(x1 - w * 0.5f - 3.0f, y0 + px * 0.5f + 1.0f, w * 0.5f + 3.0f, px * 0.5f + 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.7f);
            r.AddText(x1 - 3.0f, y0 + 1.0f, buf, px, 0.6f, 1.0f, 0.6f, 1.0f, Renderer::HAlign::Right);
        }
        for (int i = 0; i < g_count; ++i) g_e[i].drawnThisFrame = false;
    }
}
// Put this first in the { } around every box's Draw call. It times the box
// (PROF), counts its vertices (VertexTally), feeds the rate and cost labels
// (BoxStats) and tells layout mode which box owns what is drawn. A box drawn
// without it works, but is missing from all four.
#define DRAWN(name) PROF(name); VertexTally PROF_CONCAT(prof_verts_, __LINE__)(name); \
    static const int PROF_CONCAT(bs_tag_, __LINE__) = BoxStats::Tag(name); BoxStats::Scope PROF_CONCAT(bs_scope_, __LINE__)(PROF_CONCAT(bs_tag_, __LINE__))

    void PresentBody(IDXGISwapChain* swapChain)
    {
        DXGI_SWAP_CHAIN_DESC desc;
        if (FAILED(swapChain->GetDesc(&desc)))
            return;

        // Ignore tiny/offscreen swapchains (CEF UI surfaces etc.) -- only draw on
        // something plausibly the main game view. 640x480 is a chosen limit:
        // above any small interface surface, below any real game resolution.
        if (desc.BufferDesc.Width < 640 || desc.BufferDesc.Height < 480)
            return;

        // HUD off and no message showing: only its on/off key is looked at.
        if (!Shortcuts::OverlayEnabled() && !Shortcuts::MessageShowing())
        {
            Shortcuts::Poll();
            if (!Shortcuts::OverlayEnabled() && !Shortcuts::MessageShowing())
            {
                FrameLatency::SetWanted(false);
                return;
            }
        }

        // DLL-cost panel (Profiler.h): count the frame, and time the D3D
        // setup up to the first widget as its own entry.
        Profiler::FrameTick();
        static const int s_setupSlot = Profiler::Slot("D3D setup");
        Profiler::Scope setupTiming(s_setupSlot);

        // Step logging for the first few frames only, so a fault is pinpointed
        // without spamming the log for the rest of the session.
        static int s_traceFrames = 0;
        const bool trace = (s_traceFrames < 3);
        if (trace) Log::Write("  step 1: desc %ux%u", desc.BufferDesc.Width, desc.BufferDesc.Height);

        if (!BindTo(swapChain))
            return;
        if (trace) Log::Write("  step 2: bound OK");
        g_frameCarsRead = false;   // a fresh car snapshot for this frame (FrameCars)

        // Fresh RTV every frame, released at the end of it -- see BindTo for
        // why it is not kept between frames.
        ID3D11Texture2D* backBuffer = nullptr;
        if (FAILED(swapChain->GetBuffer(0, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&backBuffer))) || !backBuffer)
            return;
        if (trace) Log::Write("  step 3: got backbuffer");

        g_rtv = nullptr;
        HRESULT hr = g_device->CreateRenderTargetView(backBuffer, nullptr, &g_rtv);
        backBuffer->Release();

        if (FAILED(hr) || !g_rtv)
        {
            if (trace) Log::Write("  step 4: CreateRenderTargetView FAILED hr=0x%08X", hr);
            return;
        }
        if (trace) Log::Write("  step 4: RTV created");

        SaveState(g_context, g_stateBackup);
        g_stateSaved = true;
        // Nothing we draw uses these stages; a game-bound GS/HS/DS would
        // swallow or warp the HUD draws (review F164). Restored afterwards.
        g_context->GSSetShader(nullptr, nullptr, 0);
        g_context->HSSetShader(nullptr, nullptr, 0);
        g_context->DSSetShader(nullptr, nullptr, 0);
        if (trace) Log::Write("  step 5: state saved");

        // One BeginFrame/EndFrame for all boxes. EndFrame draws nothing if no
        // box queued anything.
        const int sw = static_cast<int>(desc.BufferDesc.Width);
        const int sh = static_cast<int>(desc.BufferDesc.Height);
        g_renderer.BeginFrame(g_context, g_rtv, sw, sh);
        setupTiming.Stop();
        // Driving HUD only makes sense while actually driving -- the session
        // monitor and menus still fire UpdateTelemetry/UpdateScoring with
        // stale or placeholder data (e.g. gear "N", speed 0) that would
        // otherwise show up over the monitor/UI screens.
        //
        // Timed separately, so the spike log can say which of them it was
        // (all three used to share one "Shortcuts" entry).
        {
            PROF("Shortcuts poll");
            Shortcuts::Poll();
        }
        {
            PROF("Car layout");
            CarLayout::Poll(); // after Shortcuts::Poll: needs the toggles loaded
        }
        {
            PROF("Shortcuts poll");
            if (Shortcuts::OverlayEnabled())
                Shortcuts::NoteRealtime(g_inRealtime);
        }

        // Display latency (GetFrameStatistics, after the real Present) is
        // only measured while something shows it: the perf line with Display
        // Latency or the Input Lag estimate (which needs it) switched on.
        {
            const FrameLatencyConfig& fl = g_frameLatencyConfig;
            FrameLatency::SetWanted(Shortcuts::OverlayEnabled() && Shortcuts::Visible(Shortcuts::Perf) && fl.enabled
                                    && (fl.showDisplayLatency || fl.showInputLagEstimate));
        }

        // Text plate style is pushed once per frame from config, then left
        // on -- widgets that paint their own panel switch it off around their
        // own text and switch it back.
        {
            const TextBackgroundConfig& tb = g_textBackgroundConfig;
            // Unscaled: AddText already scales the plate with the text size,
            // so scaling here too made plates smaller below 4K (review F154).
            g_renderer.SetTextBackgroundStyle(tb.r, tb.g, tb.b, tb.alpha,
                                              tb.paddingPx, tb.cornerRadiusPx);
            g_renderer.SetTextBackground(tb.enabled);
        }

        // Marks every remembered panel unseen; each panel re-registers as it
        // draws. Deliberately not a clear -- see the note in Layout.h.
        Layout::BeginFrame(sw, sh);
        SettingsBox::Poll(desc.OutputWindow, sw, sh);
        {
            // The floating notes: not while driving, even with the mouse pointer
            // showing (user, 2027-01-02). The car stands still, or layout
            // mode or the shortcut list was opened.
            bool notDriving = !g_inRealtime || Layout::Preview();
            const bool hudOn = Shortcuts::OverlayEnabled();
            if (hudOn && !notDriving && Layout::IsCursorVisible())
            {
                const CarSnapshot& cars = FrameCars();
                for (int i = 0; i < cars.count; ++i)
                    if (cars.cars[i].isPlayer) { notDriving = fabsf(cars.cars[i].speedMps) < 0.5f; break; }
            }
            HoverHelp::Begin(g_renderer, desc.OutputWindow, sw, sh, hudOn && notDriving);
        }
        Layout::DrawBacking(g_renderer);

        bool mapControls = false, sideBarControls = false;   // layout mode's own controls, drawn last

        // Master switch, checked once around the whole overlay rather than
        // per panel. Its own toast still draws (below) -- otherwise the key
        // that turned everything off could never be found again.
        if (Shortcuts::OverlayEnabled())
        {
            // Driving widgets only draw while actually in the car -- layout
            // mode is deliberately used FROM THE COCKPIT (see Layout.cpp),
            // not from the monitor/garage. Out of the car, only the perf
            // overlay below stays up, as the one "the plugin is alive" sign.
            if (g_inRealtime || Shortcuts::ListOpen())
            {
                // Each panel timed for the DLL-cost panel (Profiler.h).
                // Cover boxes first: they hide the car's own display, and
                // every panel of ours draws on top of them.
                if (Shortcuts::Visible(Shortcuts::CoverBoxes))
                    { DRAWN("Cover boxes"); CoverBox::Draw(g_renderer, sw, sh); }
                if (Shortcuts::Visible(Shortcuts::Radar))
                    { DRAWN("Radar"); DrawRadar(sw, sh); }
                if (Shortcuts::Visible(Shortcuts::SideBar))
                    { DRAWN("Side bars"); g_proximityHue.Draw(g_renderer, sw, sh, FrameCars()); sideBarControls = true; }
                if (Shortcuts::Visible(Shortcuts::PedalTrace))
                    { DRAWN("Pedal trace"); PedalTrace::Draw(g_renderer, sw, sh); }
                if (Shortcuts::Visible(Shortcuts::Gear))
                    { DRAWN("Gear + speed"); GearDisplay::Draw(g_renderer, sw, sh); }
                // Tyre lockup and shift stats: own switches, not tied to Gear.
                if (Shortcuts::Visible(Shortcuts::TyreLockup) || Shortcuts::Visible(Shortcuts::ShiftStats))
                    { DRAWN("Tyre lockup + shift stats"); GearDisplay::DrawExtras(g_renderer, sw, sh); }
                // Track alerts + PIT LIMIT reminder: own entry point, so they
                // show with the Gear panel hidden (review F47).
                { DRAWN("Track alerts"); GearDisplay::DrawAlerts(g_renderer, sw, sh); }
                // Drawn if EITHER delta row is on -- LapDelta::Draw gates the two
                // rows individually.
                if (Shortcuts::Visible(Shortcuts::LapDelta) || Shortcuts::Visible(Shortcuts::BestDelta))
                    { DRAWN("Lap delta"); LapDelta::Draw(g_renderer, sw, sh); }
                // DRS sign: its own panel, not tied to the delta bars (review F51).
                if (Shortcuts::Visible(Shortcuts::Drs))
                    { DRAWN("DRS"); LapDelta::DrawDrs(g_renderer, sw, sh); }
                if (Shortcuts::Visible(Shortcuts::MiniSector))
                    { DRAWN("Mini-sectors"); MiniSector::Draw(g_renderer, sw, sh); }
                if (Shortcuts::Visible(Shortcuts::TyreTemps))
                    { DRAWN("Tyre temps"); TyreTemps::Draw(g_renderer, sw, sh); }
                if (Shortcuts::Visible(Shortcuts::FfbGraph))
                    { DRAWN("FFB graph"); FfbGraph::Draw(g_renderer, sw, sh); }
                if (Shortcuts::Visible(Shortcuts::TrackMap))
                {
                    DRAWN("Track map");
                    TrackMap::Draw(g_renderer, sw, sh);
                    mapControls = true;
                }
                if (Shortcuts::Visible(Shortcuts::RelativeTiming))
                    { DRAWN("Relative"); RelativeTiming::Draw(g_renderer, sw, sh); }
                { DRAWN("Gap box"); RelativeTiming::DrawGapBox(g_renderer, sw, sh); }
                // No master switch: the fuel, tyres and brake bias boxes each
                // have their own row. The old "Fuel + tyres" row hid all three
                // together, which read as the separate rows not working.
                { DRAWN("Fuel + tyres"); FuelTyrePanel::Draw(g_renderer, sw, sh); }
                { DRAWN("Fuel save"); FuelSave::Draw(g_renderer, sw, sh); }
                { DRAWN("Tyre target"); TyreSave::Draw(g_renderer, sw, sh); }
                { DRAWN("Engine temps"); EngineTemps::Draw(g_renderer, sw, sh); }
                { DRAWN("Brake temps"); BrakeTemps::Draw(g_renderer, sw, sh); }
                { DRAWN("FFB strength"); FfbLevel::Draw(g_renderer, sw, sh); }
                { DRAWN("Track conditions"); Conditions::Draw(g_renderer, sw, sh); }
                { DRAWN("Session multipliers"); SessionMults::Draw(g_renderer, sw, sh); }
                { DRAWN("G-force"); GForce::Draw(g_renderer, sw, sh); }
                { DRAWN("Last lap"); LastLap::Draw(g_renderer, sw, sh); }
                { DRAWN("Button log"); ButtonLog::Draw(g_renderer, sw, sh); }
                { DRAWN("Tyre wear spread"); WearSpread::Draw(g_renderer, sw, sh); }
                if (Shortcuts::Visible(Shortcuts::BrakeCue))
                    { DRAWN("Brake cue"); BrakeCue::Draw(g_renderer, sw, sh); }
            }
            // Frametime stats deliberately draw everywhere, menus included.
            if (Shortcuts::Visible(Shortcuts::Perf))
                { DRAWN("Frametime stats"); DrawPerfOverlay(sw, sh); }
            // Benchmark box: like the perf line, everywhere (it only samples
            // while the player's telemetry is live).
            { DRAWN("Benchmark"); Benchmark::Draw(g_renderer, sw, sh, desc.OutputWindow); }
            if (Shortcuts::Visible(Shortcuts::Clock))
                { DRAWN("Clock"); DrawClock(sw, sh); }
            // Not timed: it only hands one message to the toast, once.
            ShowUpdateNotice();
            // Times itself (as "DLL cost panel").
            if (Shortcuts::Visible(Shortcuts::DllCost))
            {
                // Tags past the box-stats ones: only for the drag view.
                Layout::SetOwnerTag(BoxStats::kMax);
                Layout::ContentScope content(g_renderer, BoxStats::kMax);
                Profiler::Draw(g_renderer, sw, sh);
                Layout::SetOwnerTag(-1);
            }
            // Rate + cost labels on every box (option), after all boxes drew.
            if (g_dllCostConfig.showBoxStats)
                BoxStats::Draw(g_renderer, sh);
            else
                for (int i = 0; i < BoxStats::g_count; ++i) BoxStats::g_e[i].drawnThisFrame = false;
        }
        // After every panel has drawn (and registered), so the hit-test uses
        // this frame's real rectangles rather than the previous frame's.
        {
            PROF("Layout");
            Layout::KeepOnScreen(sw, sh);
            Layout::TilePoll(sw, sh, g_inRealtime || Layout::Preview());
            // Before Layout::Poll: a press on these is not a box drag.
            TrackMap::PollLayoutControls(sw, sh, desc.OutputWindow);
            g_proximityHue.PollLayoutControls(sw, sh, desc.OutputWindow);
            Layout::Poll(desc.OutputWindow, sw, sh);
            Layout::Draw(g_renderer, sw, sh, g_inRealtime);
            // Over the boxes and their outlines, each in its own top layer.
            // The side bars' second: it keeps clear of the map's.
            if (!Layout::Moving())
            {
                if (mapControls) TrackMap::DrawLayoutControls(g_renderer, sw, sh);
                if (sideBarControls) g_proximityHue.DrawLayoutControls(g_renderer, sw, sh);
            }
        }

        // The knob bar, rotary lists and messages are temporary boxes: above
        // every panel's text as well as its shapes.
        g_renderer.BeginTopLayer();
        {
            PROF("Shortcuts draw");
            Layout::SetOwnerTag(BoxStats::kMax + 1);
            Layout::ContentScope content(g_renderer, BoxStats::kMax + 1);
            Shortcuts::Draw(g_renderer, sw, sh, desc.OutputWindow);
            Layout::SetOwnerTag(-1);
            if (Layout::Active()) LayoutSpotNote();
        }
        { PROF("Settings window"); SettingsBox::Draw(g_renderer, sw, sh); }
        { PROF("Hover help"); HoverHelp::Draw(g_renderer, sw, sh); }
        Layout::ApplyDragView(g_renderer, sw, sh);   // only while a box is being moved
        // Every panel above only queues geometry; this is where it is all
        // uploaded and drawn (timed inside, upload and draw separately).
        LogPanelVertices();
        g_renderer.EndFrame();
        // GPU timestamp for the benchmark box: after the HUD's own draws, on
        // the immediate context, on this (Present) thread only.
        Benchmark::OnGpuMark(g_device, g_context);
        if (trace) Log::Write("  step 6: draw done");

        PROF("D3D setup"); // restore + release, to the end of the frame
        RestoreState(g_context, g_stateBackup);
        g_stateSaved = false;
        if (trace) Log::Write("  step 7: state restored");

        g_rtv->Release();
        g_rtv = nullptr;
        if (trace) { Log::Write("  step 8: frame complete"); ++s_traceFrames; }
    }
}

void Overlay::OnPresent(IDXGISwapChain* swapChain)
{
    if (g_permanentlyDisabled)
        return;

    if (!g_loggedFirstPresent)
    {
        g_loggedFirstPresent = true;
        Log::Write("OnPresent: first present seen, swapchain=%p", swapChain);
    }

    // Never let a fault in overlay code take the game down with it.
    __try
    {
        PresentBody(swapChain);
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        // Previously this reset state and retried every frame, which re-created
        // D3D resources forever and eventually killed the process. Give up instead.
        const DWORD exceptionCode = GetExceptionCode();

        // Reset the stack guard page FIRST, before doing anything else --
        // including logging. A stack overflow consumes the guard page, and
        // the thread is left in an unsafe state (unable to detect the NEXT
        // overflow -- silently corrupting memory instead of faulting --
        // and on some CRT versions unable to safely run much further code
        // at all) until it's restored. Calling Log::Write or anything else
        // BEFORE this reset risks running on a stack that has no remaining
        // safety margin at all. This is the game's own render thread -- the
        // same one any other Present hook (RTSS notably) runs its own logic
        // on -- so leaving it in that state could plausibly break more than
        // just this overlay.
        if (exceptionCode == EXCEPTION_STACK_OVERFLOW)
            _resetstkoflw();

        ++g_faultCount;
        Log::Write("OnPresent: EXCEPTION #%d (code 0x%08X)", g_faultCount, exceptionCode);
        // Out to disk soon regardless of g_inRealtime -- by the save thread,
        // not here: no disk write on the render thread (review F280). The
        // learned pass also writes the log; RequestAll would write the INI too.
        Persist::RequestLearned();

        // The normal path releases g_rtv itself once it's done drawing (see
        // the end of PresentBody) -- a fault caught between that RTV being
        // created and that release running would otherwise leak the COM
        // reference every time this handler fires.
        // Give the game back its own pipeline and render target (review
        // F163): otherwise our RTV stays bound and its next ResizeBuffers
        // can fail. Guarded, since the context may be what faulted.
        if (g_stateSaved && g_context)
        {
            __try { RestoreState(g_context, g_stateBackup); }
            __except (EXCEPTION_EXECUTE_HANDLER) {}
        }
        g_stateSaved = false;
        if (g_rtv) { g_rtv->Release(); g_rtv = nullptr; }
        g_boundSwapChain = nullptr;
        // Free the renderer's objects before forgetting them, so the next
        // Init doesn't leak the old set (F163).
        if (g_rendererReady)
        {
            __try { g_renderer.Shutdown(); }
            __except (EXCEPTION_EXECUTE_HANDLER) {}
        }
        g_rendererReady = false;

        if (g_faultCount >= 3)
        {
            g_permanentlyDisabled = true;
            Log::Write("OnPresent: 3 faults -- overlay permanently disabled, game left untouched");
        }
    }
}

namespace
{
    void OnResizeBody()
    {
        // RTVs are per-frame, so nothing of ours holds a buffer reference
        // here. Just drop the cached binding so it re-derives after the
        // resize -- cheap now: on the same device BindTo keeps the renderer.
        Log::Write("OnResize: dropping cached binding");
        g_boundSwapChain = nullptr;
    }
}

void Overlay::OnResize()
{
    if (g_permanentlyDisabled)
        return;

    // A resolution/display-mode change is exactly the moment the swapchain's
    // buffers and possibly the device itself are in flux -- unlike OnPresent,
    // this used to run completely unguarded, so any fault here (e.g. a stale
    // device reference caught mid-transition) would take the whole game down
    // with it instead of just disabling the overlay.
    __try
    {
        OnResizeBody();
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        const DWORD exceptionCode = GetExceptionCode();

        // Reset the guard page FIRST -- see OnPresent's handler for why
        // this must happen before any other code runs, logging included.
        if (exceptionCode == EXCEPTION_STACK_OVERFLOW)
            _resetstkoflw();

        ++g_faultCount;
        Log::Write("OnResize: EXCEPTION #%d (code 0x%08X)", g_faultCount, exceptionCode);

        g_rtv = nullptr;
        g_boundSwapChain = nullptr;
        g_rendererReady = false;

        if (g_faultCount >= 3)
        {
            g_permanentlyDisabled = true;
            Log::Write("OnResize: 3 faults -- overlay permanently disabled, game left untouched");
        }
    }
}

ID3D11DeviceContext* Overlay::GetContext()
{
    return g_context;
}

bool Overlay::IsMainSwapChain(IDXGISwapChain* swapChain)
{
    return g_boundSwapChain == nullptr || g_boundSwapChain == swapChain;
}
