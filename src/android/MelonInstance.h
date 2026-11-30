#ifndef MELONINSTANCE_H
#define MELONINSTANCE_H

#include <atomic>
#include <sched.h>
#include <string>
#include <mutex>
#include "net/NetSyncFrameRunner.h"
#include "net/MultiplayerRoom.h"
#include "Args.h"
#include "Configuration.h"
#include "NDS.h"
#include "MelonDS.h"
#include "SaveManager.h"
#include "frontend/RewindManager.h"
#include "renderer/FrameQueue.h"
#include "renderer/Renderer.h"
#include "renderer/ScreenshotRenderer.h"
#include "retroachievements/RetroAchievementsManager.h"
#include "net/Net.h"

using namespace melonDS;

namespace MelonDSAndroid
{

class MelonInstance
{

public:
    MelonInstance(int instanceId, std::shared_ptr<EmulatorConfiguration> configuration, std::unique_ptr<melonDS::NDSArgs> args, std::shared_ptr<Net> net, std::unique_ptr<ScreenshotRenderer> screenshotRenderer, int consoleType);
    ~MelonInstance();

    int getInstanceId() { return instanceId; }
    int getRadioInstanceId() const;

    bool loadRom(std::string romPath, std::string sramPath);
    bool loadGbaRom(std::string romPath, std::string sramPath);
    void loadRumblePak();
    void loadGbaMemoryExpansion();
    bool bootFirmware();
    void start();
    void reset();
    melonDS::u32 runFrame();
    void stop();

    void touchScreen(u16 x, u16 y);
    void releaseScreen();
    void pressKey(u32 key);
    void releaseKey(u32 key);
    int readAudioOutput(s16* buffer, int length);
    int queuedAudioFrames() const;
    bool takeScreenshot();
    void loadCheats(std::list<Cheat> cheats);
    int sendNetPacket(u8* data, int length);
    int receiveNetPacket(u8* data);

    Frame* getPresentationFrame(std::optional<std::chrono::time_point<std::chrono::steady_clock>> deadline);

    void updateConfiguration(std::shared_ptr<EmulatorConfiguration> newConfiguration);
    void requestNdsSaveWrite(const u8* saveData, u32 saveLength, u32 writeOffset, u32 writeLength);
    void requestGbaSaveWrite(const u8* saveData, u32 saveLength, u32 writeOffset, u32 writeLength);
    void requestFirmwareSaveWrite(const u8* saveData, u32 saveLength, u32 writeOffset, u32 writeLength);
    bool saveState(Savestate* state);
    bool loadState(Savestate* state);
    RewindWindow getRewindWindow();
    bool loadRewindState(RewindSaveState rewindSaveState);
    void setupAchievements(
        std::list<RetroAchievements::RAAchievement> achievements,
        std::list<RetroAchievements::RALeaderboard> leaderboards,
        std::optional<std::string> richPresenceScript
    );
    void unloadRetroAchievementsData();
    std::string getRichPresenceStatus();
    std::vector<RetroAchievements::RARuntimeAchievement> getRuntimeAchievements();

private:
    void updateRenderer();
    bool startFrameSync();
    void stopFrameSync();
    u32 runSynchronizedFrame(const std::array<MultiplayerRoom::FrameInput, 2>& inputs,
                             bool startKartLink, const std::array<u32, 2>& kartControls);
    bool prepareKartLinkControl(u32& control);
    MultiplayerRoom::FrameInput readLocalFrameInput() const;
    static void applyFrameInput(NDS& core, const MultiplayerRoom::FrameInput& input);
    void setBatteryLevels();
    void setDateTime();
    void saveRewindState(RewindSaveState* rewindSaveState);

private:
    int instanceId;
    int consoleType;
    NDS* nds;
    NDS* parkedNds = nullptr;
    std::array<std::unique_ptr<NDS>, 2> syncCores{};
    std::unique_ptr<NetSyncFrameRunner> localRadio;
    bool localMultiplayerGraphics = false;
    bool kartLinkEligible = false;
    bool kartLinkActive = false;
    std::atomic<bool> syncStartRequested{false};
    std::atomic<u32> touchInput{0};
    std::atomic<u32> inputMask;
    mutable std::mutex audioCoreMutex;
    u64 syncRomHash = 0;
    u32 syncFrame = 0;
    int syncSlot = -1;
    pid_t syncAffinityThread = 0;
    cpu_set_t syncPreviousAffinity{};
#ifdef PITAHAYA_NETSYNC_DEDICATED
    cpu_set_t syncPrimaryAffinity{};
#endif
#ifdef PITAHAYA_NETSYNC_BENCHMARK
    u64 syncTraceSession = 0;
    u64 syncTracePress = 0;
    u64 syncTraceApplied = 0;
    u32 syncTraceInputFrame = 0;
#endif
    void preferNetSyncPerformanceCores();
    void restoreNetSyncAffinity();
    melonDS::MacAddress standaloneMac{};
    void updateMultiplayerMac();
    std::shared_ptr<Net> net;

    std::unique_ptr<RetroAchievements::RetroAchievementsManager> retroAchievementsManager;
    std::unique_ptr<SaveManager> ndsSave;
    std::unique_ptr<SaveManager> gbaSave;
    std::unique_ptr<SaveManager> firmwareSave;

    std::shared_ptr<EmulatorConfiguration> currentConfiguration;
    FrameQueue frameQueue;
    std::unique_ptr<ScreenshotRenderer> screenshotRenderer;
    RewindManager rewindManager;
    Renderer currentRenderer;
    bool isRenderConfigurationDirty;
    int frame;
};

}

#endif
