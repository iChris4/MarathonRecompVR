#pragma once

#include <hid/message/messages.h>
#include <hid/peripheral/gamepad.h>
#include <xr/xr.h>

namespace HID
{
    // VR: the motion controllers as an Xbox pad (layout in xr/xr_input.h).
    // Attached to the first user while a VR session exists, next to any real
    // pad, whose input it merges with (PeripheralUser::GetState); it never takes
    // a user of its own (PeripheralUser::IsFree). Its input only counts while
    // the headset has focus, whatever the window's.
    class VRGamepad : public Gamepad
    {
    public:
        HID_MAKE_PERIPHERAL_ID(3);

        virtual std::string GetName() const override
        {
            return "VR Controllers";
        }

        virtual XAMINPUT_GAMEPAD GetState() override
        {
            if (!VR::GetGamepad(m_State))
                m_State = {};

            m_LastState = m_State;

            return m_State;
        }

        virtual bool SetVibration(const XAMINPUT_VIBRATION& in_rVibration, const uint32_t in_duration = 5000) override
        {
            m_LastVibration = in_rVibration;

            // Re-applied to the hands every headset frame until the game stops it.
            VR::SetRumble(in_rVibration.wLeftMotorSpeed, in_rVibration.wRightMotorSpeed);

            return true;
        }

        virtual bool OnProcessMessage(IMessage& io_rMessage) override
        {
            if (io_rMessage.Is<MsgSetVibration>())
            {
                const auto pMsgSetVibration = static_cast<MsgSetVibration*>(&io_rMessage);

                SetVibration(pMsgSetVibration->Vibration, pMsgSetVibration->Duration);
            }

            return Gamepad::OnProcessMessage(io_rMessage);
        }
    };
}
