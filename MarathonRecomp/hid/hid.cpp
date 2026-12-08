#include "hid.h"
#include <hid/peripheral/vr_gamepad.h>
#include <ui/game_window.h>
#include <user/config.h>
#include <xr/xr.h>

namespace HID
{
    bool GetState(uint32_t in_userIndex, XAMINPUT_STATE* out_pState)
    {
        static uint32_t packetNumber{};

        if (!out_pState)
            return false;

        if (const auto pUser = GetManager()->GetUser(in_userIndex))
        {
            XAMINPUT_STATE state
            {
                .dwPacketNumber = packetNumber++,
                .Gamepad = pUser->GetState()
            };

            *out_pState = state;

            // VR: holding both thumbsticks in on any of the first player's pads
            // for a second recentres the view.
            if (in_userIndex == 0)
            {
                constexpr uint16_t bothThumbsticks = XAMINPUT_GAMEPAD_LEFT_THUMB | XAMINPUT_GAMEPAD_RIGHT_THUMB;
                VR::UpdateRecenterButtons((state.Gamepad.wButtons & bothThumbsticks) == bothThumbsticks);
            }

            return true;
        }

        return false;
    }

    bool SetState(uint32_t in_userIndex, XAMINPUT_VIBRATION* in_pVibration)
    {
        if (!in_pVibration)
            return false;

        if (const auto pUser = GetManager()->GetUser(in_userIndex))
        {
            pUser->SetVibration(*in_pVibration);
            return true;
        }

        return false;
    }

    bool GetCapabilities(uint32_t in_userIndex, XAMINPUT_CAPABILITIES* out_pCapabilities)
    {
        if (!out_pCapabilities)
            return false;

        if (const auto pUser = GetManager()->GetUser(in_userIndex))
        {
            XAMINPUT_CAPABILITIES capabilities
            {
                .Type = XAMINPUT_DEVTYPE_GAMEPAD,
                .SubType = XAMINPUT_DEVSUBTYPE_GAMEPAD,
                .Flags = 0,
                .Gamepad = pUser->GetState(),
                .Vibration = pUser->GetVibration()
            };

            *out_pCapabilities = capabilities;

            return true;
        }

        return false;
    }

    bool IsInputAllowed()
    {
        // In VR the player looks at the headset, not the window; the headset's focus is what counts.
        return GameWindow::s_isFocused || Config::AllowBackgroundInput || VR::IsInputFocused();
    }

    void AttachVRGamepad()
    {
        if (GetManager()->Find(VRGamepad::ID))
            return;

        GetManager()->GetUser(0)->Attach(std::make_shared<VRGamepad>());
    }
}
