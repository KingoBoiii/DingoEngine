#pragma once

#include "DingoEngine/Audio/AudioEngine.h"

namespace Dingo
{

	namespace Internal { struct MiniAudioData; struct SoundSlot; struct MiniAudioStream; struct MiniAudioCapture; }

	namespace Internal
	{
		// Silences the playback device itself, under the master volume, so nothing the game sets can unmute it.
		void MuteAudioOutput(AudioEngine& engine);
	}

	// miniaudio implementation of the AudioEngine interface. miniaudio is fully hidden
	// behind an opaque pointer (Internal::MiniAudioData) — no miniaudio type appears in
	// this header; every ma_* type and call is confined to MiniAudioEngine.cpp and the
	// engine-internal MiniAudioData.h. This is the audio counterpart to JoltPhysics3D.
	class MiniAudioEngine final : public AudioEngine
	{
	public:
		MiniAudioEngine() = default;
		~MiniAudioEngine() override;

		void Initialize() override;
		void Shutdown() override;
		bool IsValid() const override;
		void Update() override;

		std::shared_ptr<AudioClip> LoadClip(const std::filesystem::path& filepath) override;

		AudioSoundId Play(const std::shared_ptr<AudioClip>& clip, const SoundPlayParams& params) override;
		void PlayOneShot(const std::shared_ptr<AudioClip>& clip, float volume) override;
		void PlayOneShot(const std::shared_ptr<AudioClip>& clip, const glm::vec3& position, float volume) override;
		void PlayOneShot(const std::shared_ptr<AudioClip>& clip, AudioBusId bus, float volume) override;
		void PlayOneShot(const std::shared_ptr<AudioClip>& clip, const glm::vec3& position, AudioBusId bus, float volume) override;

		AudioBusId CreateBus(std::string_view name, AudioBusId parent) override;
		void DestroyBus(AudioBusId bus) override;
		AudioBusId FindBus(std::string_view name) const override;
		std::string GetBusName(AudioBusId bus) const override;
		bool IsBusValid(AudioBusId bus) const override;
		std::uint32_t GetBusCount() const override;

		void SetBusVolume(AudioBusId bus, float volume) override;
		float GetBusVolume(AudioBusId bus) const override;
		void SetBusMuted(AudioBusId bus, bool muted) override;
		bool IsBusMuted(AudioBusId bus) const override;
		void PauseBus(AudioBusId bus) override;
		void ResumeBus(AudioBusId bus) override;
		bool IsBusPaused(AudioBusId bus) const override;
		void StopBus(AudioBusId bus) override;

		AudioSoundId CreateStream(const AudioStreamDesc& desc, const SoundPlayParams& params) override;
		std::uint32_t PushStreamFrames(AudioSoundId stream, const std::int16_t* frames, std::uint32_t frameCount) override;
		std::uint32_t PushStreamFrames(AudioSoundId stream, const float* frames, std::uint32_t frameCount) override;
		std::uint32_t GetQueuedStreamFrames(AudioSoundId stream) const override;

		std::vector<AudioCaptureDevice> EnumerateCaptureDevices() const override;
		bool StartCapture(const AudioCaptureDesc& desc) override;
		void StopCapture() override;
		AudioCaptureState GetCaptureState() const override;
		std::string GetCaptureDeviceId() const override;
		std::uint32_t ReadCaptured(std::int16_t* frames, std::uint32_t maxFrames) override;
		std::uint32_t ReadCaptured(float* frames, std::uint32_t maxFrames) override;
		std::uint32_t GetCapturedFrames() const override;
		std::uint64_t GetCaptureOverruns() const override;
		bool SetCaptureDevice(const std::string& deviceId) override;
		void SetCaptureGain(float gain) override;
		void SetCaptureNoiseGate(bool enabled, float thresholdDb, float attackMs, float releaseMs) override;
		float GetCaptureLevel() const override;
		bool IsCaptureGateOpen() const override;

		// Test hooks: the capture test closes the device and feeds known frames through the
		// device thread's processing, so gain, gate and overruns are checked without a microphone.
		void DetachCaptureDeviceForTest();
		void FeedCaptureForTest(const float* frames, std::uint32_t frameCount);
		void SimulateCaptureLossForTest();

		void Stop(AudioSoundId sound) override;
		void Pause(AudioSoundId sound) override;
		void Resume(AudioSoundId sound) override;
		bool IsPlaying(AudioSoundId sound) const override;

		void SetVolume(AudioSoundId sound, float volume) override;
		void SetPitch(AudioSoundId sound, float pitch) override;
		void SetLooping(AudioSoundId sound, bool looping) override;
		void SetPosition(AudioSoundId sound, const glm::vec3& position) override;
		void SetAttenuation(AudioSoundId sound, const SoundAttenuation& attenuation) override;

		void SetMasterVolume(float volume) override;
		float GetMasterVolume() const override;
		std::uint32_t GetActiveSoundCount() const override;

		void SetDefaultAttenuation(const SoundAttenuation& attenuation) override;
		const SoundAttenuation& GetDefaultAttenuation() const override;

		void SetListenerPosition(const glm::vec3& position) override;
		void SetListenerOrientation(const glm::vec3& forward, const glm::vec3& up) override;

	private:
		// Resolves a handle to its live slot, or nullptr if the handle is invalid/stale.
		Internal::SoundSlot* ResolveSlot(AudioSoundId id) const;
		Internal::MiniAudioStream* ResolveStream(AudioSoundId id) const;
		Internal::MiniAudioCapture* RunningCapture() const;
		bool SwitchCaptureDevice(const std::string& deviceId, const char* caller);
		// Moves a capture whose device stopped on its own to Lost and tries the default once.
		void PollCaptureDevice();

		// Tears down a live slot's ma_sound and bumps its generation so any handle
		// pointing at it goes stale. Shared by Stop(), the Update() reap, and Shutdown().
		void ReleaseSlot(Internal::SoundSlot& slot);

		// The live bus's slot index, or nullopt if the id is invalid/stale.
		std::optional<std::uint32_t> ResolveBus(AudioBusId id) const;
		// True when bus `index` is `ancestor` or sits under it.
		bool IsUnderBus(std::uint32_t index, std::uint32_t ancestor) const;
		void StopSoundsUnder(std::uint32_t busIndex);
		void ApplyBusVolume(std::uint32_t index);

	private:
		friend void Internal::MuteAudioOutput(AudioEngine& engine);

		Internal::MiniAudioData* m_Data = nullptr;
		SoundAttenuation m_DefaultAttenuation;
	};

}
