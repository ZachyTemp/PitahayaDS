#include <ctime>
#include <chrono>
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <filesystem>
#include <fstream>
#include <limits>
#include <unistd.h>
#include <GLES3/gl3.h>
#include "Args.h"
#include "GPU3D_Compute.h"
#include "Configuration.h"
#include "DSi.h"
#include "DSiSupport.h"
#include "DSi_I2C.h"
#include "GPU3D_OpenGL.h"
#include "MelonDS.h"
#include "MelonInstance.h"
#include "net/MarioKartRaceLink.h"
#include "net/MultiplayerRoom.h"
#include "NDS.h"
#include "NDSCart.h"
#include "net/Net_Slirp.h"
#include "Platform.h"
#include "SDCardArgsBuilder.h"

using namespace std;
using namespace melonDS;
using namespace melonDS::Platform;

namespace MelonDSAndroid
{

const int kRewindBufferSize = 1024 * 1024 * 20; // Use 20MB per savestate
const int kRewindScreenshotSize = 256 * 384 * 4;

MelonInstance::MelonInstance(int instanceId, std::shared_ptr<EmulatorConfiguration> configuration, std::unique_ptr<melonDS::NDSArgs> args, std::shared_ptr<Net> net, std::unique_ptr<ScreenshotRenderer> screenshotRenderer, int consoleType) :
    instanceId(instanceId),
    currentConfiguration(configuration),
    net(net),
    screenshotRenderer(std::move(screenshotRenderer)),
    consoleType(consoleType),
    rewindManager(configuration->rewindEnabled, configuration->rewindLengthSeconds, configuration->rewindCaptureSpacingSeconds, kRewindBufferSize, kRewindScreenshotSize)
{
    // Software renderer is always used during initialisation. Actual renderer will be set of first frame run
    currentRenderer = Renderer::Software;
    isRenderConfigurationDirty = true;
    inputMask = 0xFFF;
    frame = 0;

    net->RegisterInstance(instanceId);

    if (consoleType == 1)
    {
        melonDS::DSiArgs &dsiArgs = static_cast<melonDS::DSiArgs &>(*args);
        nds = new DSi(std::move(dsiArgs), this);
    }
    else
    {
        nds = new NDS(std::move(*args), this);
    }

    standaloneMac = nds->SPI.GetFirmware().GetHeader().MacAddr;
    updateMultiplayerMac();

    // The Android frame limiter targets 60 Hz. Configure the blip resampler
    // before either thread starts, keeping its state on the emulation thread.
    nds->SPU.SetOutputSkew(60.0 / 59.8260982880808);

    if (configuration->userInternalFirmwareAndBios)
    {
        std::filesystem::path firmwarePath = MelonDSAndroid::internalFilesDir;
        firmwarePath /= "wfcsettings.bin";
        firmwareSave = std::make_unique<SaveManager>(firmwarePath);
    }
    else
    {
        std::string firmwarePathString;
        if (consoleType == 1)
            firmwarePathString = configuration->dsiFirmwarePath;
        else
            firmwarePathString = configuration->dsFirmwarePath;

        firmwareSave = std::make_unique<SaveManager>(firmwarePathString);
    }

    // All instances have a RetroAchievements manager, but only the first instance will actually load achievements
    retroAchievementsManager = std::make_unique<RetroAchievements::RetroAchievementsManager>(nds);

    nds->Reset();
    setBatteryLevels();
    setDateTime();
}

MelonInstance::~MelonInstance()
{
    stopFrameSync();
    frameQueue.clear();
    net->UnregisterInstance(instanceId);
    delete nds;
}

bool MelonInstance::loadRom(std::string romPath, std::string sramPath)
{
    unique_ptr<u8[]> romData;
    unique_ptr<u8[]> sramData;
    u32 romFileLength = 0;
    u32 sramFileLength = 0;

    // ROM file loading
    Platform::FileHandle* romFile = Platform::OpenFile(romPath, FileMode::Read);
    if (!romFile)
        return false;

    u64 length = Platform::FileLength(romFile);
    if (length > 0x40000000)
    {
        Platform::CloseFile(romFile);
        return false;
    }

    romFileLength = (u32) length;
    Platform::FileRewind(romFile);
    romData = make_unique<u8[]>(romFileLength);
    size_t nread = Platform::FileRead(romData.get(), (size_t) romFileLength, 1, romFile);
    Platform::CloseFile(romFile);
    if (nread != 1)
    {
        return false;
    }

    // SRAM file loading
    FileHandle* sramFile = Platform::OpenFile(sramPath, FileMode::Read);
    if (!sramFile)
    {
        return false;
    }
    else if (!Platform::CheckFileWritable(sramPath))
    {
        return false;
    }

    sramFileLength = (u32) Platform::FileLength(sramFile);

    FileRewind(sramFile);
    sramData = std::make_unique<u8[]>(sramFileLength);
    FileRead(sramData.get(), sramFileLength, 1, sramFile);
    CloseFile(sramFile);

    NDSCart::NDSCartArgs cartargs{
        // Don't load the SD card itself yet, because we don't know if
        // the ROM is homebrew or not.
        // So this is the card we *would* load if the ROM were homebrew.
        .SDCard = std::nullopt, // getSDCardArgs("DLDI"), // TODO: Re-enable this
        .SRAM = std::move(sramData),
        .SRAMLength = sramFileLength,
    };

    auto cart = NDSCart::ParseROM(std::move(romData), romFileLength, this, std::move(cartargs));
    if (!cart)
    {
        return false;
    }

    nds->SetNDSCart(std::move(cart));
    ndsSave = std::make_unique<SaveManager>(sramPath);

    return true;
}

bool MelonInstance::loadGbaRom(std::string romPath, std::string sramPath)
{
    unique_ptr<u8[]> romData;
    unique_ptr<u8[]> sramData = nullptr;
    u32 romFileLength = 0;
    u32 sramFileLength = 0;

    // ROM file loading
    Platform::FileHandle* romFile = Platform::OpenFile(romPath, FileMode::Read);
    if (!romFile)
        return false;

    u64 length = Platform::FileLength(romFile);
    if (length > 0x40000000)
    {
        Platform::CloseFile(romFile);
        return false;
    }

    romFileLength = length;
    Platform::FileRewind(romFile);
    romData = make_unique<u8[]>(romFileLength);
    size_t nread = Platform::FileRead(romData.get(), (size_t) romFileLength, 1, romFile);
    Platform::CloseFile(romFile);
    if (nread != 1)
    {
        return false;
    }

    FileHandle* saveFile = Platform::OpenFile(sramPath, FileMode::Read);
    if (!saveFile)
    {
        return false;
    }
    else if (!Platform::CheckFileWritable(sramPath))
    {
        return false;
    }

    sramFileLength = (u32) FileLength(saveFile);

    if (sramFileLength > 0)
    {
        FileRewind(saveFile);
        sramData = std::make_unique<u8[]>(sramFileLength);
        FileRead(sramData.get(), sramFileLength, 1, saveFile);
    }
    CloseFile(saveFile);

    auto cart = GBACart::ParseROM(std::move(romData), romFileLength, std::move(sramData), sramFileLength, this);
    if (!cart)
    {
        return false;
    }

    nds->SetGBACart(std::move(cart));
    gbaSave = std::make_unique<SaveManager>(sramPath);

    return true;
}

void MelonInstance::loadRumblePak()
{
    auto rumblePakCart = GBACart::LoadAddon(GBAAddon_RumblePak, this);
    nds->SetGBACart(std::move(rumblePakCart));
}

void MelonInstance::loadGbaMemoryExpansion()
{
    auto memoryExpansionCart = GBACart::LoadAddon(GBAAddon_RAMExpansion, this);
    nds->SetGBACart(std::move(memoryExpansionCart));
}

bool MelonInstance::bootFirmware()
{
    if (nds->NeedsDirectBoot())
        return false;

    return true;
}

void MelonInstance::start()
{
    auto cart = nds->NDSCartSlot.GetCart();
    if (nds->ConsoleType == 1 && cart != nullptr && cart->GetHeader().IsDSiWare() && !currentConfiguration->showBootScreen)
    {
        auto dsi = (DSi*) nds;
        DSiSupport::SetupDSiDirectBoot(dsi);
    }
    else if (!currentConfiguration->showBootScreen || nds->NeedsDirectBoot())
    {
        // This seems to be unused, but it's required
        std::string romName;
        nds->SetupDirectBoot(romName);
    }
    nds->Start();

    screenshotRenderer->init();
}

void MelonInstance::updateMultiplayerMac()
{
    auto address = standaloneMac;
    const int player = MultiplayerRoom::LocalPlayerId();
    if (player > 0) {
        address[3] += player;
        address[4] += player * 0x44;
        address[5] += player * 0x10;
    }
    auto& header = nds->SPI.GetFirmware().GetHeader();
    if (header.MacAddr != address) {
        header.MacAddr = address;
        header.UpdateChecksum();
    }
}

namespace {
class ScopedLocalRadio {
public:
    explicit ScopedLocalRadio(MPInterface* radio) { MPInterface::SetThreadInterface(radio); }
    ~ScopedLocalRadio() { MPInterface::SetThreadInterface(nullptr); }
};
}

#ifdef PITAHAYA_NETSYNC_BENCHMARK
static u64 netSyncBenchmarkTime()
{
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}
#endif

void MelonInstance::preferNetSyncPerformanceCores()
{
    cpu_set_t allowed;
    if (sched_getaffinity(0, sizeof(allowed), &allowed) != 0)
        return;

    std::array<unsigned, CPU_SETSIZE> capacity{};
    unsigned best = 0;
    unsigned weakest = std::numeric_limits<unsigned>::max();
    for (int cpu = 0; cpu < CPU_SETSIZE; ++cpu) {
        if (!CPU_ISSET(cpu, &allowed))
            continue;
        auto path = "/sys/devices/system/cpu/cpu" + std::to_string(cpu) + "/cpu_capacity";
        if (!(std::ifstream(path) >> capacity[cpu]))
            return;
        best = std::max(best, capacity[cpu]);
        weakest = std::min(weakest, capacity[cpu]);
    }
    if (!best || best == weakest)
        return;

    cpu_set_t performance;
    CPU_ZERO(&performance);
    for (int cpu = 0; cpu < CPU_SETSIZE; ++cpu) {
        if (capacity[cpu] == best)
            CPU_SET(cpu, &performance);
    }
    if (CPU_COUNT(&performance) < 2)
        return;

#ifdef PITAHAYA_NETSYNC_DEDICATED
    CPU_ZERO(&syncPrimaryAffinity);
    int first = -1;
    int second = -1;
    for (int cpu = 0; cpu < CPU_SETSIZE; ++cpu) {
        if (!CPU_ISSET(cpu, &performance))
            continue;
        if (first < 0)
            first = cpu;
        else {
            second = cpu;
            break;
        }
    }
    const int primary = syncSlot == 0 ? first : second;
    const int replica = syncSlot == 0 ? second : first;
    cpu_set_t replicaAffinity;
    CPU_ZERO(&replicaAffinity);
    CPU_SET(replica, &replicaAffinity);
    // The worker inherits the caller's affinity when it is created.
    if (sched_setaffinity(0, sizeof(replicaAffinity), &replicaAffinity) == 0) {
        syncAffinityThread = gettid();
        syncPreviousAffinity = allowed;
        CPU_SET(primary, &syncPrimaryAffinity);
        Log(LogLevel::Info, "NetSync bench requested primary CPU %d, replica CPU %d\n", primary, replica);
        return;
    }
    Log(LogLevel::Warn, "NetSync bench could not assign a replica CPU; using the shared core policy\n");
#endif
    if (sched_setaffinity(0, sizeof(performance), &performance) == 0) {
        syncAffinityThread = gettid();
        syncPreviousAffinity = allowed;
        Log(LogLevel::Info, "NetSync running on %d performance cores\n", CPU_COUNT(&performance));
    }
}

void MelonInstance::restoreNetSyncAffinity()
{
    if (syncAffinityThread > 0) {
        sched_setaffinity(syncAffinityThread, sizeof(syncPreviousAffinity), &syncPreviousAffinity);
        syncAffinityThread = 0;
    }

}

int MelonInstance::getRadioInstanceId() const
{
    if (parkedNds)
        return NDS::Current == syncCores[1].get() ? 1 : 0;
    return instanceId;
}

bool MelonInstance::startFrameSync()
{
    const auto* source = nds->GetNDSCart();
    const int slot = MultiplayerRoom::LocalPlayerId();
    if (consoleType != 0 || !source || slot < 0 || slot > 1)
        return false;

    const bool marioKart = std::memcmp(source->GetHeader().GameCode, "AMC", 3) == 0;
    const auto* rom = source->GetROM();
    const u32 length = source->GetROMLength();
    u64 romHash = 14695981039346656037ULL;
    for (u32 i = 0; i < length; ++i) {
        romHash ^= rom[i];
        romHash *= 1099511628211ULL;
    }

    std::vector<u8> peerSave;
    const u32 saveLength = source->GetSaveMemoryLength();
    const auto* localSave = source->GetSaveMemory();
    if (!MultiplayerRoom::ExchangeBootSave(romHash ? romHash : 1, localSave, saveLength, peerSave))
        return false;

    std::array<std::unique_ptr<NDS>, 2> cores;
    for (int i = 0; i < 2; ++i) {
        NDSArgs args;
        auto& firmwareHeader = args.Firmware.GetHeader();
        firmwareHeader.MacAddr = DEFAULT_MAC;
        firmwareHeader.MacAddr[5] += i;
        firmwareHeader.UpdateChecksum();

        auto cart = NDSCart::ParseROM(rom, length, this);
        if (!cart)
            return false;
        auto core = std::make_unique<NDS>(std::move(args), this);
        core->GPU.NetSync = true;
        static_cast<SoftRenderer&>(core->GPU.GetRenderer3D()).SetPairedScanlines(marioKart);
        core->GPU.SkipRender = i != slot;
        core->GPU.SkipHiddenDisplay = i != slot && marioKart;
        if (i != slot)
            core->SPU.DisableHostOutput();
        core->SetNDSCart(std::move(cart));
        cores[i] = std::move(core);
    }

    syncRomHash = romHash ? romHash : 1;
    syncFrame = 0;
    kartLinkActive = false;
    kartLinkEligible = std::memcmp(source->GetHeader().GameCode, "AMCE", 4) == 0 &&
                       MultiplayerRoom::HasMarioKartRaceLinkPeer();
#ifdef PITAHAYA_NETSYNC_BENCHMARK
    syncTraceSession = netSyncBenchmarkTime();
    syncTracePress = syncTraceApplied = 0;
    syncTraceInputFrame = 0;
#endif
    localRadio = std::make_unique<NetSyncFrameRunner>(*cores[0], *cores[1]);
    ScopedLocalRadio radio(localRadio.get());
    {
        std::lock_guard lock(audioCoreMutex);
        parkedNds = nds;
        syncCores = std::move(cores);
        syncSlot = slot;
        nds = syncCores[slot].get();
        touchInput = 0;
        for (int i = 0; i < 2; ++i) {
            auto& core = syncCores[i];
            NDS::Current = core.get();
            // Cart save writes are suppressed only while the solo console is parked.
            if (saveLength)
                core->GetNDSCart()->SetSaveMemory(i == slot ? localSave : peerSave.data(), saveLength);
            core->Reset();
            core->RTC.SetDateTime(2026, 1, 1, 20, 0, 0);
            core->SetupDirectBoot("");
            core->Start();
        }
        NDS::Current = nds;
        nds->SPU.SetOutputSkew(60.0 / 59.8260982880808);
    }
    auto& renderer = static_cast<SoftRenderer&>(nds->GPU.GetRenderer3D());
    renderer.SetThreaded(true, nds->GPU);
    if (currentConfiguration->renderer == Renderer::OpenGl) {
        const auto& settings = static_cast<const OpenGlRenderSettings&>(*currentConfiguration->renderSettings);
        renderer.SetHalfRate3D(settings.halfRate3D);
    } else if (currentConfiguration->renderer == Renderer::Software) {
        const auto& settings = static_cast<const SoftwareRenderSettings&>(*currentConfiguration->renderSettings);
        renderer.SetHalfRate3D(settings.halfRate3D);
    }
    currentRenderer = Renderer::Software;
    isRenderConfigurationDirty = false;
    preferNetSyncPerformanceCores();
    if (!localRadio->Start()) {
        stopFrameSync();
        return false;
    }
#ifdef PITAHAYA_NETSYNC_DEDICATED
    if (syncAffinityThread && CPU_COUNT(&syncPrimaryAffinity)) {
        if (sched_setaffinity(0, sizeof(syncPrimaryAffinity), &syncPrimaryAffinity) == 0)
            Log(LogLevel::Info, "NetSync bench dedicated emulation cores active\n");
        else {
            restoreNetSyncAffinity();
            Log(LogLevel::Warn, "NetSync bench could not assign the primary CPU\n");
        }
    }
#endif
    MultiplayerRoom::SetFrameInputReader([](void* context) {
        return static_cast<const MelonInstance*>(context)->readLocalFrameInput();
    }, this);
    Log(LogLevel::Info, "NetSync initialized with two local consoles (player %d)\n", slot + 1);
    return true;
}

void MelonInstance::stopFrameSync()
{
    if (!parkedNds)
        return;
    MultiplayerRoom::SetFrameInputReader(nullptr, nullptr);
    localRadio->Stop();
    {
        ScopedLocalRadio radio(localRadio.get());
        std::lock_guard lock(audioCoreMutex);
        nds = parkedNds;
        for (auto& core : syncCores) {
            NDS::Current = core.get();
            core.reset();
        }
        NDS::Current = nds;
        const u32 touch = touchInput.load(std::memory_order_relaxed);
        applyFrameInput(*nds, {static_cast<u16>(inputMask.load(std::memory_order_relaxed)),
            static_cast<u8>(touch), static_cast<u8>(touch >> 8), (touch >> 16) != 0});
        parkedNds = nullptr;
    }
    localRadio.reset();
    kartLinkActive = kartLinkEligible = false;
    restoreNetSyncAffinity();
    isRenderConfigurationDirty = true;
}

MultiplayerRoom::FrameInput MelonInstance::readLocalFrameInput() const
{
    const u32 touch = touchInput.load(std::memory_order_relaxed);
    return {static_cast<u16>(inputMask.load(std::memory_order_relaxed) & 0x0fff),
        static_cast<u8>(touch), static_cast<u8>(touch >> 8), (touch >> 16) != 0};
}

void MelonInstance::applyFrameInput(NDS& core, const MultiplayerRoom::FrameInput& input)
{
    core.SetKeyMask(input.keys);
    if (input.touching)
        core.TouchScreen(input.x, input.y);
    else
        core.ReleaseScreen();
}

bool MelonInstance::prepareKartLinkControl(u32& control)
{
    if (kartLinkActive)
        return MarioKartRaceLink::OutgoingControl(*nds, control);
    if (!kartLinkEligible)
        return true;
    // Both replicas are idle between calls to AdvanceFrame. Probe their own
    // game state and instructions before offering an authoritative handoff.
    for (unsigned i = 0; i < syncCores.size(); ++i) {
        NDS::Current = syncCores[i].get();
        if (!MarioKartRaceLink::Ready(*syncCores[i], i)) {
            NDS::Current = nds;
            return true;
        }
    }
    NDS::Current = nds;
    if (MarioKartRaceLink::Aligned(*syncCores[0], *syncCores[1]) &&
        MarioKartRaceLink::OutgoingControl(*nds, control))
        MultiplayerRoom::OfferMarioKartRaceLink(syncFrame, control);
    return true;
}

u32 MelonInstance::runSynchronizedFrame(const std::array<MultiplayerRoom::FrameInput, 2>& inputs,
                                        bool startKartLink, const std::array<u32, 2>& kartControls)
{
    ScopedLocalRadio radio(localRadio.get());
    u32 lines = 263;
    if (startKartLink) {
        localRadio->Stop();
        NDS::Current = nds;
        kartLinkActive = MarioKartRaceLink::Begin(*nds, syncSlot);
        if (!kartLinkActive) {
            MultiplayerRoom::Stop();
            return 0;
        }
        // Paired rows already reduce the raster cost. Present new track geometry
        // every frame even if the solo profile enables alternate-frame 3D.
        static_cast<SoftRenderer&>(nds->GPU.GetRenderer3D()).SetHalfRate3D(false);
        Log(LogLevel::Info, "Mario Kart switched to one DS per player at frame %u\n", syncFrame);
    }
    if (kartLinkActive) {
        if (!nds->IsRunning() || !MarioKartRaceLink::Apply(*nds, inputs, kartControls)) {
            MultiplayerRoom::Stop();
            return 0;
        }
        applyFrameInput(*nds, inputs[syncSlot]);
        if (startKartLink) {
            if (!MarioKartRaceLink::AdvanceFirstFrame(*nds, syncSlot, lines)) {
                MultiplayerRoom::Stop();
                return 0;
            }
        } else {
            lines = nds->RunFrame();
        }
        ++syncFrame;
        return lines;
    }
    for (int i = 0; i < 2; ++i) {
        auto& core = *syncCores[i];
        NDS::Current = &core;
        applyFrameInput(core, inputs[i]);
    }
    if (!localRadio->AdvanceFrame(syncSlot, lines))
        MultiplayerRoom::Stop();
    syncFrame++;
    NDS::Current = nds;
    return lines;
}

void MelonInstance::reset()
{
    if (MultiplayerRoom::FrameSyncEnabled()) {
        syncStartRequested = true;
        return;
    }
    stopFrameSync();
    updateMultiplayerMac();
    nds->Reset();
    setBatteryLevels();
    setDateTime();

    // If there is a cart inserted, check if direct boot is required
    if (nds->GetNDSCart())
    {
        if (!currentConfiguration->showBootScreen || nds->NeedsDirectBoot())
        {
            // This seems to be unused, but it's required
            std::string romName;
            nds->SetupDirectBoot(romName);
        }
    }

    rewindManager.Reset();
    retroAchievementsManager->Reset();
    nds->Start();
}

u32 MelonInstance::runFrame()
{
    if (syncStartRequested.exchange(false) && MultiplayerRoom::FrameSyncEnabled() && !parkedNds) {
        if (!startFrameSync()) {
            MultiplayerRoom::Stop();
            Log(LogLevel::Error, "Could not start both multiplayer consoles or exchange their saves\n");
        }
    }
    if (parkedNds && (!MultiplayerRoom::FrameSyncEnabled() || (syncFrame > 0 && MultiplayerRoom::Peers().size() != 2)))
        stopFrameSync();
    std::array<MultiplayerRoom::FrameInput, 2> syncInputs;
    u64* guestPressOutput = nullptr;
#ifdef PITAHAYA_NETSYNC_BENCHMARK
    const u64 exchangeStart = parkedNds ? netSyncBenchmarkTime() : 0;
    u64 guestPress = 0;
    if (parkedNds)
        guestPressOutput = &guestPress;
#endif
    bool startKartLink = false;
    u32 localKartControl = 0;
    std::array<u32, 2> kartControls{};
    if (parkedNds) {
        if (!prepareKartLinkControl(localKartControl)) {
            MultiplayerRoom::Stop();
            return 0;
        }
        if (!MultiplayerRoom::ExchangeFrameInput(syncFrame, syncRomHash, {}, syncInputs, guestPressOutput,
                &startKartLink, localKartControl, &kartControls))
            return 0;
    }
#ifdef PITAHAYA_NETSYNC_BENCHMARK
    const u64 exchangeEnd = parkedNds ? netSyncBenchmarkTime() : 0;
    if (guestPress) {
        syncTracePress = guestPress;
        syncTraceInputFrame = syncFrame + 1;
    }
#endif
    const bool useLocalMultiplayerGraphics = MultiplayerRoom::IsConnected() && !MultiplayerRoom::FrameSyncEnabled();
    nds->SetLocalWirelessTiming(useLocalMultiplayerGraphics && nds->ConsoleType == 0);
    if (localMultiplayerGraphics != useLocalMultiplayerGraphics) {
        localMultiplayerGraphics = useLocalMultiplayerGraphics;
        isRenderConfigurationDirty = true;
    }
    if (isRenderConfigurationDirty && !parkedNds)
    {
        updateRenderer();
        isRenderConfigurationDirty = false;
    }

    int screenWidth;
    int screenHeight;
    if (currentRenderer == Renderer::OpenGl)
    {
        int scale = static_cast<GLRenderer &>(nds->GPU.GetRenderer3D()).GetScaleFactor();
        screenWidth = 256 * scale;
        screenHeight = (192 + 1) * scale;
    }
    else if (currentRenderer == Renderer::Compute)
    {
        auto computeRenderSettings = static_cast<ComputeRenderSettings&>(*currentConfiguration->renderSettings);
        int scale = computeRenderSettings.scale;
        screenWidth = 256 * scale;
        screenHeight = (192 + 1) * scale;
    }
    else
    {
        screenWidth = 256;
        screenHeight = 192 + 1;
    }

    Frame* renderFrame = frameQueue.getRenderFrame();
#ifdef PITAHAYA_NETSYNC_BENCHMARK
    renderFrame->netSync = {};
#endif
    const bool isRendererAccelerated = nds->GPU.GetRenderer3D().Accelerated;
    renderFrame->staged = parkedNds && !isRendererAccelerated;

    EGLDisplay currentDisplay = EGL_NO_DISPLAY;
    if (!renderFrame->staged)
    {
        currentDisplay = eglGetCurrentDisplay();
        // Delete old render fence
        if (renderFrame->renderFence)
        {
            eglDestroySyncKHR(currentDisplay, renderFrame->renderFence);
            renderFrame->renderFence = 0;
        }

        // Ensure presentation is finished
        if (renderFrame->presentFence)
        {
            eglWaitSyncKHR(currentDisplay, renderFrame->presentFence, 0);
        }

        // Validate frame after ensuring that the frame has finished presenting
        frameQueue.validateRenderFrame(renderFrame, screenWidth, screenHeight * 2);
    }

    [[unlikely]] if (nds->GPU.GetRenderer3D().NeedsShaderCompile())
    {
        // Compile all required shaders at once
        do
        {
            int currentShader;
            int shadersCount;
            nds->GPU.GetRenderer3D().ShaderCompileStep(currentShader, shadersCount);
        }
        while (nds->GPU.GetRenderer3D().NeedsShaderCompile());
    }

    if (isRendererAccelerated)
    {
        int backBuffer = nds->GPU.FrontBuffer ? 0 : 1;
        nds->GPU.GetRenderer3D().SetOutputTexture(backBuffer, renderFrame->frameTexture);
    }

#ifdef PITAHAYA_NETSYNC_BENCHMARK
    const u64 computeStart = parkedNds ? netSyncBenchmarkTime() : 0;
    if (guestPress)
        syncTraceApplied = computeStart;
#endif
    u32 nLines = parkedNds ? runSynchronizedFrame(syncInputs, startKartLink, kartControls) : nds->RunFrame();
#ifdef PITAHAYA_NETSYNC_BENCHMARK
    if (computeStart) {
        renderFrame->netSync = {syncTraceSession, 0, syncTracePress, syncTraceApplied,
            syncTraceInputFrame, syncFrame, static_cast<u32>((exchangeEnd - exchangeStart) / 1000),
            static_cast<u32>((netSyncBenchmarkTime() - computeStart) / 1000)};
    }
#endif
    if (!parkedNds)
        retroAchievementsManager->FrameUpdate();

    const bool isSleeping = nds->CPUStop & CPUStop_Sleep;
    if (renderFrame->staged)
    {
        if (!isSleeping)
        {
            const auto& screens = nds->GPU.Framebuffer[nds->GPU.FrontBuffer];
            renderFrame->stageSoftwareFrame(screens[0].get(), screens[1].get());
        }
    }
    else if (!isRendererAccelerated)
    {
        int frontbuf = nds->GPU.FrontBuffer;
        if (nds->GPU.Framebuffer[frontbuf][0] && nds->GPU.Framebuffer[frontbuf][1])
        {
            glBindTexture(GL_TEXTURE_2D, renderFrame->frameTexture);
            glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 256, 192, GL_RGBA, GL_UNSIGNED_BYTE, nds->GPU.Framebuffer[frontbuf][0].get());
            glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 192 + 2, 256, 192, GL_RGBA, GL_UNSIGNED_BYTE, nds->GPU.Framebuffer[frontbuf][1].get());
            glBindTexture(GL_TEXTURE_2D, 0);
        }
    }
    if (!isSleeping) [[likely]]
    {
        if (!renderFrame->staged) {
            renderFrame->renderFence = eglCreateSyncKHR(currentDisplay, EGL_SYNC_FENCE_KHR, nullptr);
            glFlush();
        }
#ifdef PITAHAYA_NETSYNC_BENCHMARK
        if (renderFrame->netSync.session)
            renderFrame->netSync.readyNs = netSyncBenchmarkTime();
#endif
        frameQueue.pushRenderedFrame(renderFrame);
    }
    else
    {
        frameQueue.discardRenderedFrame(renderFrame);
    }

    if (ndsSave)
        ndsSave->CheckFlush();

    if (gbaSave)
        gbaSave->CheckFlush();

    if (firmwareSave)
        firmwareSave->CheckFlush();

    frame++;
    bool needsRewindCapture = !parkedNds && rewindManager.ShouldCaptureState(frame);
    bool needsScreenshot = screenshotRenderer->isScreenshotPending();

    if (needsRewindCapture || needsScreenshot) [[unlikely]]
        screenshotRenderer->renderScreenshot(&nds->GPU, currentRenderer, renderFrame);

    if (needsRewindCapture)
    {
        auto nextRewindState = rewindManager.GetNextRewindSaveState(frame);
        saveRewindState(nextRewindState);
    }

    return nLines;
}

void MelonInstance::stop()
{
    retroAchievementsManager = nullptr;
    screenshotRenderer->cleanup();
}

void MelonInstance::touchScreen(u16 x, u16 y)
{
    std::lock_guard lock(audioCoreMutex);
    touchInput = 0x10000u | (std::min<u16>(y, 191) << 8) | std::min<u16>(x, 255);
    if (!parkedNds) nds->TouchScreen(x, y);
    else MultiplayerRoom::SendLocalInputChanged(readLocalFrameInput());
}

void MelonInstance::releaseScreen()
{
    std::lock_guard lock(audioCoreMutex);
    touchInput = 0;
    if (!parkedNds) nds->ReleaseScreen();
    else MultiplayerRoom::SendLocalInputChanged(readLocalFrameInput());
}

void MelonInstance::pressKey(u32 key)
{
    std::lock_guard lock(audioCoreMutex);
    // Special handling for Lid input
    if (key == 16 + 7)
    {
        if (!parkedNds) nds->SetLidClosed(true);
    }
    else
    {
        inputMask &= ~(1 << key);
        if (!parkedNds) nds->SetKeyMask(inputMask);
        else MultiplayerRoom::SendLocalInputChanged(readLocalFrameInput());
    }
}

void MelonInstance::releaseKey(u32 key)
{
    std::lock_guard lock(audioCoreMutex);
    // Special handling for Lid input
    if (key == 16 + 7)
    {
        if (!parkedNds) nds->SetLidClosed(false);
    }
    else
    {
        inputMask |= (1 << key);
        if (!parkedNds) nds->SetKeyMask(inputMask);
        else MultiplayerRoom::SendLocalInputChanged(readLocalFrameInput());
    }
}

int MelonInstance::readAudioOutput(s16* buffer, int length)
{
    std::lock_guard lock(audioCoreMutex);
    return nds->SPU.ReadOutput(buffer, length);
}

int MelonInstance::queuedAudioFrames() const
{
    std::lock_guard lock(audioCoreMutex);
    return nds->SPU.GetOutputSize();
}

bool MelonInstance::takeScreenshot()
{
    return screenshotRenderer->takeScreenshot();
}

void MelonInstance::loadCheats(std::list<Cheat> cheats)
{
    if (parkedNds) return;
    std::vector<ARCode> codeList;

    for (auto cheat : cheats)
    {
        ARCode arCode {
            .Enabled = true,
            .Code = cheat.code,
        };
        codeList.push_back(arCode);
    }

    nds->AREngine.Cheats = codeList;
}

int MelonInstance::sendNetPacket(u8* data, int length)
{
    return parkedNds ? 0 : net->SendPacket(data, length, instanceId);
}

int MelonInstance::receiveNetPacket(u8* data)
{
    return parkedNds ? 0 : net->RecvPacket(data, instanceId);
}

Frame* MelonInstance::getPresentationFrame(std::optional<std::chrono::time_point<std::chrono::steady_clock>> deadline)
{
    return frameQueue.getPresentFrame(deadline);
}

void MelonInstance::updateConfiguration(std::shared_ptr<EmulatorConfiguration> newConfiguration)
{
    if (nds)
    {
        nds->SPU.SetInterpolation(static_cast<AudioInterpolation>(newConfiguration->audioSettings.audioInterpolation));
        nds->SPU.SetDegrade10Bit(static_cast<AudioBitDepth>(newConfiguration->audioSettings.audioBitrate));
    }

    rewindManager.UpdateRewindSettings(newConfiguration->rewindEnabled, newConfiguration->rewindLengthSeconds, newConfiguration->rewindCaptureSpacingSeconds);

    currentConfiguration = newConfiguration;
    isRenderConfigurationDirty = true;
}

void MelonInstance::requestNdsSaveWrite(const u8* saveData, u32 saveLength, u32 writeOffset, u32 writeLength)
{
    if (parkedNds) return;
    if (ndsSave)
        ndsSave->RequestFlush(saveData, saveLength, writeOffset, writeLength);
}

void MelonInstance::requestGbaSaveWrite(const u8* saveData, u32 saveLength, u32 writeOffset, u32 writeLength)
{
    if (parkedNds) return;
    if (gbaSave)
        gbaSave->RequestFlush(saveData, saveLength, writeOffset, writeLength);
}

void MelonInstance::requestFirmwareSaveWrite(const u8* saveData, u32 saveLength, u32 writeOffset, u32 writeLength)
{
    if (parkedNds) return;
    if (firmwareSave)
        firmwareSave->RequestFlush(saveData, saveLength, writeOffset, writeLength);
}

bool MelonInstance::saveState(Savestate* state)
{
    if (parkedNds) return false;
    if (!retroAchievementsManager->DoSavestate(state))
        return false;

    return nds->DoSavestate(state);
}

bool MelonInstance::loadState(Savestate* state)
{
    if (parkedNds) return false;
    if (!retroAchievementsManager->DoSavestate(state))
        return false;

    if (nds->DoSavestate(state))
    {
        if (currentRenderer == Renderer::OpenGl)
            nds->GPU.GetRenderer3D().RestartFrame(nds->GPU);

        setBatteryLevels();
        setDateTime();
        return true;
    }
    else
    {
        return false;
    }
}

RewindWindow MelonInstance::getRewindWindow()
{
    return RewindWindow {
        .currentFrame = frame,
        .rewindStates = rewindManager.GetRewindWindow(),
    };
}

bool MelonInstance::loadRewindState(RewindSaveState rewindSaveState)
{
    Savestate* savestate = new Savestate(rewindSaveState.buffer, rewindSaveState.bufferContentSize, false);
    if (savestate->Error)
    {
        delete savestate;
        return false;
    }

    bool result = loadState(savestate);
    if (result)
    {
        frame = rewindSaveState.frame;
        rewindManager.OnRewindFromState(rewindSaveState);
    }

    delete savestate;

    return result;
}

void MelonInstance::setupAchievements(
    std::list<RetroAchievements::RAAchievement> achievements,
    std::list<RetroAchievements::RALeaderboard> leaderboards,
    std::optional<std::string> richPresenceScript
)
{
    if (instanceId == 0)
    {
        retroAchievementsManager->LoadAchievements(achievements);
        retroAchievementsManager->LoadLeaderboards(leaderboards);
        if (richPresenceScript)
            retroAchievementsManager->SetupRichPresence(*richPresenceScript);
    }
}

void MelonInstance::unloadRetroAchievementsData()
{
    retroAchievementsManager->UnloadEverything();
}

std::string MelonInstance::getRichPresenceStatus()
{
    if (instanceId == 0 && retroAchievementsManager)
        return retroAchievementsManager->GetRichPresenceStatus();
    else
        return "";
}

std::vector<RetroAchievements::RARuntimeAchievement> MelonInstance::getRuntimeAchievements()
{
    if (instanceId == 0 && retroAchievementsManager)
        return retroAchievementsManager->GetRuntimeAchievements();
    else
        return { };
}

void MelonInstance::updateRenderer()
{
    Renderer newRenderer = localMultiplayerGraphics ? Renderer::Software : currentConfiguration->renderer;

    if (newRenderer != currentRenderer)
    {
        switch (newRenderer)
        {
            case Renderer::Software:
                nds->GPU.SetRenderer3D(std::make_unique<SoftRenderer>());
                break;
            case Renderer::OpenGl:
                nds->GPU.SetRenderer3D(GLRenderer::New());
                break;
            case Renderer::Compute:
                nds->GPU.SetRenderer3D(ComputeRenderer::New());
                break;
            default: __builtin_unreachable();
        }
        currentRenderer = newRenderer;
    }

    if (localMultiplayerGraphics) {
        auto& renderer = static_cast<SoftRenderer&>(nds->GPU.GetRenderer3D());
        renderer.SetThreaded(true, nds->GPU);
        renderer.SetHalfRate3D(true);
        return;
    }

    switch (newRenderer)
    {
        case Renderer::Software:
        {
            auto softwareRenderSettings = static_cast<SoftwareRenderSettings&>(*currentConfiguration->renderSettings);
            auto& renderer = static_cast<SoftRenderer&>(nds->GPU.GetRenderer3D());
            renderer.SetThreaded(softwareRenderSettings.threadedRendering, nds->GPU);
            renderer.SetHalfRate3D(softwareRenderSettings.halfRate3D);
            break;
        }
        case Renderer::OpenGl:
        {
            auto glRenderSettings = static_cast<OpenGlRenderSettings&>(*currentConfiguration->renderSettings);
            auto& renderer = static_cast<GLRenderer&>(nds->GPU.GetRenderer3D());
            renderer.SetRenderSettings(glRenderSettings.betterPolygons, glRenderSettings.scale);
            renderer.SetHalfRate3D(glRenderSettings.halfRate3D);
            break;
        }
        case Renderer::Compute:
        {
            auto computeRenderSettings = static_cast<ComputeRenderSettings&>(*currentConfiguration->renderSettings);
            static_cast<ComputeRenderer&>(nds->GPU.GetRenderer3D()).SetRenderSettings(computeRenderSettings.scale,computeRenderSettings.highResCoordinates);
            break;
        }
        default: __builtin_unreachable();
    }
}

void MelonInstance::setBatteryLevels()
{
    if (consoleType == 1)
    {
        auto dsi = static_cast<DSi*>(nds);
        dsi->I2C.GetBPTWL()->SetBatteryLevel(DSi_BPTWL::batteryLevel_Full);
        dsi->I2C.GetBPTWL()->SetBatteryCharging(false);
    }
    else
    {
        nds->SPI.GetPowerMan()->SetBatteryLevelOkay(true);
    }
}

void MelonInstance::setDateTime()
{
    std::time_t t = std::time(0);
    std::tm* now = std::localtime(&t);

    nds->RTC.SetDateTime(now->tm_year + 1900, now->tm_mon + 1, now->tm_mday, now->tm_hour, now->tm_min, now->tm_sec);
}

void MelonInstance::saveRewindState(RewindSaveState* rewindSaveState)
{
    Savestate* savestate = new Savestate(rewindSaveState->buffer, rewindSaveState->bufferSize, true);
    if (saveState(savestate))
    {
        rewindSaveState->bufferContentSize = savestate->Length();
        memcpy(rewindSaveState->screenshot, screenshotRenderer->getScreenshot(), rewindSaveState->screenshotSize);
    }

    delete savestate;
}

}
