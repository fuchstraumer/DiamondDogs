#include "FileDialog.hpp"
#include "PlatformSystem.hpp"
#include "PlatformTypes.hpp"
#include <gtest/gtest.h>
#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>

namespace
{
    constexpr const char* k_Title = "DiamondDogs file dialog test";
    constexpr const wchar_t* k_WideTitle = L"DiamondDogs file dialog test";

    constexpr PlatformWindowCreateInfo k_Window
    {
        "FileDialogTest",
        nullptr,
        PlatformWindowMode::Windowed,
        640,
        480,
        50,
        50,
        60.0f,
        PlatformWindowBehaviorFlags{ true, true, true, false, false },
    };

    // Presses one button of the dialog of this test, as soon as it is there. The dialog blocks the thread of the test.
    class ButtonPresser
    {
    public:
        explicit ButtonPresser(WPARAM button) :
            thread{ [this, button]
            {
                press(button);
            } }
        {
        }

        ~ButtonPresser()
        {
            isEnded = true;
            thread.join();
        }

    private:
        void press(WPARAM button)
        {
            while (!isEnded)
            {
                std::this_thread::sleep_for(std::chrono::milliseconds{ 100 });
                const HWND dialog = FindWindowW(L"#32770", k_WideTitle);

                if (dialog != nullptr && IsWindowVisible(dialog) != FALSE)
                {
                    // again until it is gone: a dialog that still loads its folder ignores the button
                    PostMessageW(dialog, WM_COMMAND, button, 0);
                    std::this_thread::sleep_for(std::chrono::milliseconds{ 400 });
                }
            }
        }

        std::atomic<bool> isEnded{ false };
        std::thread thread;
    };

    class FileDialogTest : public ::testing::Test
    {
    protected:
        FileDialogTest() : window{ k_Window }
        {
            folder = std::filesystem::temp_directory_path() / u8"file dialog \u00e4\u732b";
            std::filesystem::create_directories(folder);
            std::ofstream{ folder / "there.noise.json" } << "{}";
        }

        ~FileDialogTest() override
        {
            std::error_code ignored;
            std::filesystem::remove_all(folder, ignored);
        }

        FileDialogParams ParamsFor(const std::filesystem::path& name) const
        {
            return FileDialogParams
            {
                .Title = k_Title,
                .FilterName = "Noise graphs",
                .FilterPattern = "*.noise.json",
                .DefaultExtension = "noise.json",
                .Folder = folder,
                .FileName = name,
            };
        }

        PlatformWindowSystem window;
        std::filesystem::path folder;
    };
}

TEST_F(FileDialogTest, OpenReturnsTheFileAndLeavesTheWorkingDirectoryAlone)
{
    const std::filesystem::path before = std::filesystem::current_path();
    const ButtonPresser presser{ IDOK };
    const FileDialogResult result = window.AskOpenFile(ParamsFor("there.noise.json"));
    ASSERT_EQ(result.Status, FileDialogStatus::Chosen);
    EXPECT_TRUE(std::filesystem::equivalent(result.File, folder / "there.noise.json"));
    EXPECT_EQ(std::filesystem::current_path(), before);
}

TEST_F(FileDialogTest, SaveAddsTheExtension)
{
    const ButtonPresser presser{ IDOK };
    const FileDialogResult result = window.AskSaveFile(ParamsFor("fresh"));
    ASSERT_EQ(result.Status, FileDialogStatus::Chosen);
    EXPECT_EQ(result.File.filename(), "fresh.noise.json");
    // the dialog only asks for a name
    EXPECT_FALSE(std::filesystem::exists(result.File));
}

TEST_F(FileDialogTest, CancelIsNotAFailure)
{
    const ButtonPresser presser{ IDCANCEL };
    const FileDialogResult result = window.AskSaveFile(ParamsFor("fresh"));
    EXPECT_EQ(result.Status, FileDialogStatus::Cancelled);
    EXPECT_TRUE(result.File.empty());
}
#endif
