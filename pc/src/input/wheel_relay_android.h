// The way from the game to the cabinet's wheel motor: the game's thread says once a frame how hard (WheelShake), a thread
// of its own tells the activity (MidvActivity.shake, WheelMotor.java), which sends it to the cabinet's service. Off the
// cabinet, or with the launch extra rumble=off, the activity does nothing with it.
#pragma once

#include "platform/os.h"

#include <android/native_activity.h>
#include <atomic>
#include <chrono>
#include <thread>

class WheelRelay
{
public:
	void start(ANativeActivity *activity)
	{
		std::thread([this, activity] { run(activity); }).detach();
	}
	// once a frame, also when nothing has changed: a frame that does not come is not made up for, so that a game that
	// hangs falls silent (WheelMotor turns the motor off after half a second without a call)
	void set(float shake) { m_shake.store(shake); m_frame.fetch_add(1); }

private:
	void run(ANativeActivity *activity)
	{
		os::pin_thread_to_core(0);
		JNIEnv *env = nullptr;
		if (activity->vm->AttachCurrentThread(&env, nullptr) != JNI_OK) return;
		jobject act = env->NewGlobalRef(activity->clazz);
		jmethodID shake = env->GetMethodID(env->GetObjectClass(act), "shake", "(F)V");
		if (!shake) { env->ExceptionClear(); activity->vm->DetachCurrentThread(); return; }
		unsigned told = 0;
		float was = 0;
		for (;;)
		{
			std::this_thread::sleep_for(std::chrono::milliseconds(8));
			const unsigned now = m_frame.load();
			if (now == told) continue;
			told = now;
			const float v = m_shake.load();
			if (v > 0 || was > 0) env->CallVoidMethod(act, shake, jfloat(v));
			if (env->ExceptionCheck()) env->ExceptionClear();
			was = v;
		}
	}
	std::atomic<float> m_shake{0};
	std::atomic<unsigned> m_frame{0};
};
