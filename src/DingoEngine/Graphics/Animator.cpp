#include "depch.h"
#include "DingoEngine/Graphics/Animator.h"
#include "DingoEngine/Graphics/AnimationClip.h"
#include "DingoEngine/Core/Jobs.h"

#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <cmath>

namespace Dingo
{

	namespace
	{

		// The key at or before `time`. Playback mostly moves forward by under a key a frame, so the
		// cursor steps; a jump (a loop wrap, a seek) falls back to a binary search.
		uint32_t FindKey(const std::vector<float>& times, float time, uint32_t& cursor)
		{
			const uint32_t last = static_cast<uint32_t>(times.size()) - 1;
			if (cursor > last)
				cursor = 0;

			if (time < times[cursor] || (cursor + 2 <= last && times[cursor + 2] <= time))
			{
				const auto it = std::upper_bound(times.begin(), times.end(), time);
				cursor = it == times.begin() ? 0 : static_cast<uint32_t>(it - times.begin()) - 1;
			}
			else if (cursor < last && times[cursor + 1] <= time)
			{
				cursor++;
			}

			return cursor;
		}

		template<typename T, typename Mix>
		T SampleTrack(const AnimationTrack<T>& track, float time, uint32_t& cursor, Mix mix)
		{
			const uint32_t key = FindKey(track.Times, time, cursor);
			if (track.Interpolation == AnimationInterpolation::Step || key + 1 >= track.Times.size() || time <= track.Times[key])
				return track.Values[key];

			const float from = track.Times[key];
			const float span = track.Times[key + 1] - from;
			return mix(track.Values[key], track.Values[key + 1], span > 0.0f ? (time - from) / span : 0.0f);
		}

		glm::vec3 MixVec3(const glm::vec3& a, const glm::vec3& b, float t) { return glm::mix(a, b, t); }
		glm::quat MixQuat(const glm::quat& a, const glm::quat& b, float t) { return glm::slerp(a, b, t); }

		void BlendJoint(JointPose& pose, const JointPose& top, float weight)
		{
			pose.Translation = glm::mix(pose.Translation, top.Translation, weight);
			pose.Scale = glm::mix(pose.Scale, top.Scale, weight);

			const glm::quat to = glm::dot(pose.Rotation, top.Rotation) < 0.0f ? -top.Rotation : top.Rotation;
			pose.Rotation = glm::normalize(pose.Rotation * (1.0f - weight) + to * weight);
		}

		void BlendPoses(std::span<JointPose> base, std::span<const JointPose> top, float weight)
		{
			if (weight <= 0.0f)
				return;

			if (weight >= 1.0f)
			{
				std::copy(top.begin(), top.end(), base.begin());
				return;
			}

			for (size_t i = 0; i < base.size(); ++i)
				BlendJoint(base[i], top[i], weight);
		}

		// Root motion is keyed in the joint's parent frame, so the rigs' rest offsets from that parent
		// give the scale, not their model-space heights: a centimetre rig under a 0.01 root scale
		// moves a rig in metres by 0.01 of its keys.
		float RestOffsetRatio(const Joint& source, const Joint& target)
		{
			const float from = glm::length(source.RestPose.Translation);
			const float to = glm::length(target.RestPose.Translation);
			return from > 1e-6f && to > 1e-6f ? to / from : 1.0f;
		}

		bool TranslationMoves(const AnimationTrack<glm::vec3>& track, const glm::vec3& rest)
		{
			const float tolerance = 1e-5f * (1.0f + glm::length(rest));
			for (const glm::vec3& value : track.Values)
			{
				if (glm::any(glm::greaterThan(glm::abs(value - rest), glm::vec3(tolerance))))
					return true;
			}
			return false;
		}

		bool AnimatesJoint(const AnimationChannel& channel, bool useTranslation, const JointPose& rest)
		{
			if (useTranslation && TranslationMoves(channel.Translation, rest.Translation))
				return true;
			for (const glm::quat& value : channel.Rotation.Values)
			{
				if (std::abs(glm::dot(value, rest.Rotation)) < 1.0f - 1e-6f)
					return true;
			}
			return false;
		}

		float ClipDuration(const AnimationClip* clip)
		{
			return clip ? clip->GetDuration() : 0.0f;
		}

		// Shows what lies under the layer and nothing of its own.
		bool IsTransparent(const AnimationState& state)
		{
			return !state.GetClip() && !state.IsBlend();
		}

		RootMotionDelta Compose(const RootMotionDelta& first, const RootMotionDelta& then)
		{
			return { first.Translation + first.Rotation * then.Translation, glm::normalize(first.Rotation * then.Rotation) };
		}

		RootMotionDelta MixMotion(const RootMotionDelta& from, const RootMotionDelta& to, float weight)
		{
			const glm::quat target = glm::dot(from.Rotation, to.Rotation) < 0.0f ? -to.Rotation : to.Rotation;
			return { glm::mix(from.Translation, to.Translation, weight), glm::normalize(from.Rotation * (1.0f - weight) + target * weight) };
		}

		// The turn about the model's vertical axis within `rotation`; none when it is a half turn about
		// a horizontal axis, which has no such part.
		glm::quat Yaw(const glm::quat& rotation)
		{
			const float length = std::sqrt(rotation.w * rotation.w + rotation.y * rotation.y);
			if (!(length > 1e-6f))
				return glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
			return glm::quat(rotation.w / length, 0.0f, rotation.y / length, 0.0f);
		}

		glm::quat RotationOf(const glm::mat4& matrix)
		{
			const glm::mat3 axes(glm::normalize(glm::vec3(matrix[0])), glm::normalize(glm::vec3(matrix[1])), glm::normalize(glm::vec3(matrix[2])));
			return glm::normalize(glm::quat_cast(axes));
		}

		JointPose DecomposePose(const glm::mat4& matrix)
		{
			JointPose pose;
			pose.Translation = glm::vec3(matrix[3]);
			pose.Scale = glm::vec3(glm::length(glm::vec3(matrix[0])), glm::length(glm::vec3(matrix[1])), glm::length(glm::vec3(matrix[2])));
			pose.Rotation = RotationOf(matrix);
			return pose;
		}

		// Three key cursors (translation, rotation, scale) per channel of each clip in the state.
		size_t CursorCount(const AnimationState& state)
		{
			size_t count = state.GetClip() ? state.GetClip()->GetChannels().size() * 3 : 0;
			for (const BlendPoint& point : state.GetPoints())
				count += point.Clip ? point.Clip->GetChannels().size() * 3 : 0;
			return count;
		}

	}

	AnimationState AnimationState::Clip(const AnimationClip* clip)
	{
		AnimationState state;
		state.m_Clip = clip;
		return state;
	}

	AnimationState AnimationState::Blend1D(std::string parameter, std::vector<BlendPoint> points)
	{
		std::stable_sort(points.begin(), points.end(), [](const BlendPoint& a, const BlendPoint& b) { return a.Value < b.Value; });

		AnimationState state;
		state.m_Parameter = std::move(parameter);
		state.m_Points = std::move(points);
		return state;
	}

	bool AnimationState::operator==(const AnimationState& other) const
	{
		if (m_Clip != other.m_Clip || m_Loop != other.m_Loop || m_Speed != other.m_Speed
			|| m_Parameter != other.m_Parameter || m_Points.size() != other.m_Points.size())
			return false;

		for (size_t i = 0; i < m_Points.size(); ++i)
		{
			if (m_Points[i].Value != other.m_Points[i].Value || m_Points[i].Clip != other.m_Points[i].Clip)
				return false;
		}
		return true;
	}

	Animator::Animator(const Skeleton* skeleton)
	{
		m_Layers.resize(1);
		SetSkeleton(skeleton);
	}

	void Animator::SetSkeleton(const Skeleton* skeleton)
	{
		m_Skeleton = skeleton;
		InvalidateBindings();
		ResetToRest();
	}

	void Animator::SetRootMotionJoint(std::string joint)
	{
		m_RootMotionJoint = std::move(joint);
		InvalidateBindings();
	}

	void Animator::InvalidateBindings()
	{
		m_Bindings.clear();
		++m_BindingEpoch;
	}

	void Animator::ResetToRest()
	{
		m_RestPoses.clear();
		m_SkeletonRevision = m_Skeleton ? m_Skeleton->GetRevision() : 0;
		if (m_Skeleton)
		{
			for (const Joint& joint : m_Skeleton->GetJoints())
				m_RestPoses.push_back(joint.RestPose);
		}

		m_LocalPoses = m_RestPoses;
		m_UpperLayersApplied = false;
		m_Scratch.resize(m_RestPoses.size());
		m_BlendScratch.resize(m_RestPoses.size());
		m_Globals = m_Skeleton ? m_Skeleton->GetRestGlobalTransforms() : std::vector<glm::mat4>();
		m_Palette = m_Skeleton ? m_Skeleton->GetRestPalette() : std::vector<glm::mat4>();

		m_Events.clear();
		m_RootMotionDelta = {};
		for (Layer& layer : m_Layers)
		{
			layer.States.clear();
			layer.FrozenPose.clear();
			layer.OneShotPending = false;
			// The clips these ranges came from may have gone with the old model.
			for (OpenRange& range : layer.OpenRanges)
				range.Clip = nullptr;
			layer.CloseRangesOnUpdate = !layer.OpenRanges.empty();
			layer.EventSerial = 0;
			layer.EventClip = nullptr;
			layer.Pose = m_RestPoses;
			layer.AppliedWeight = 0.0f;
			layer.PoseStale = true;
			if (m_Skeleton)
				ResolveMask(layer);
		}
	}

	void Animator::SyncSkeleton()
	{
		if (m_Skeleton->GetRevision() == m_SkeletonRevision)
			return;

		// Retargeting offsets come from the rest pose, so every binding is made again.
		m_SkeletonRevision = m_Skeleton->GetRevision();
		InvalidateBindings();
		for (uint32_t i = 0; i < m_RestPoses.size(); ++i)
			m_RestPoses[i] = m_Skeleton->GetJoint(i).RestPose;
	}

	Animator::Layer& Animator::EnsureLayer(uint32_t index)
	{
		if (index >= m_Layers.size())
		{
			const size_t first = m_Layers.size();
			m_Layers.resize(index + 1);
			for (size_t i = first; i < m_Layers.size(); ++i)
			{
				m_Layers[i].Pose = m_RestPoses;
				if (m_Skeleton)
					ResolveMask(m_Layers[i]);
			}
		}
		return m_Layers[index];
	}

	void Animator::ResolveMask(Layer& layer)
	{
		const std::vector<Joint>& joints = m_Skeleton->GetJoints();
		layer.Mask.assign(joints.size(), 0.0f);

		const std::string& rootName = layer.Settings.GetMaskRoot();
		const int32_t root = rootName.empty() ? Skeleton::k_InvalidJoint : m_Skeleton->FindJoint(rootName);
		if (!rootName.empty() && root == Skeleton::k_InvalidJoint)
		{
			DE_CORE_WARN("Animator: layer mask joint '{}' isn't in the skeleton, so the layer moves nothing", rootName);
			return;
		}

		std::vector<bool> excluded(joints.size(), false);
		for (const std::string& name : layer.Settings.GetExclusions())
		{
			const int32_t joint = m_Skeleton->FindJoint(name);
			if (joint == Skeleton::k_InvalidJoint)
				DE_CORE_WARN("Animator: layer mask exclusion '{}' isn't in the skeleton", name);
			else
				excluded[joint] = true;
		}

		// Parents come first, so a joint inherits its parent's answer, and an exclusion its subtree.
		for (size_t j = 0; j < joints.size(); ++j)
		{
			const int32_t parent = joints[j].Parent;
			const bool parentInside = parent >= 0 && layer.Mask[parent] > 0.0f;
			bool inside = rootName.empty() ? (parent < 0 || parentInside) : (static_cast<int32_t>(j) == root || parentInside);
			if (excluded[j])
				inside = false;
			layer.Mask[j] = inside ? 1.0f : 0.0f;
		}
	}

	bool Animator::LayerAllowed(uint32_t index) const
	{
		if (index < k_MaxLayers)
			return true;

		if (!m_LayerRangeWarned)
		{
			DE_CORE_WARN("Animator: layer {} is past the {} an animator can have, so the call is ignored", index, k_MaxLayers);
			m_LayerRangeWarned = true;
		}
		return false;
	}

	void Animator::SetLayer(uint32_t index, const AnimationLayer& settings)
	{
		if (index == 0 || !LayerAllowed(index))
			return;

		Layer& layer = EnsureLayer(index);
		layer.Settings = settings;
		if (m_Skeleton)
			ResolveMask(layer);
	}

	void Animator::SetLayerWeight(uint32_t index, float weight)
	{
		if (index != 0 && LayerAllowed(index))
			EnsureLayer(index).Settings.SetWeight(weight);
	}

	void Animator::SetFloat(std::string_view name, float value)
	{
		const auto it = m_Parameters.find(name);
		if (it != m_Parameters.end())
			it->second = value;
		else
			m_Parameters.emplace(std::string(name), value);
	}

	float Animator::GetFloat(std::string_view name) const
	{
		const auto it = m_Parameters.find(name);
		return it != m_Parameters.end() ? it->second : 0.0f;
	}

	Animator::PlayingState Animator::MakeState(const AnimationState& state)
	{
		PlayingState playing;
		playing.State = state;
		playing.Serial = m_NextSerial++;
		if (m_NextSerial == 0)
			m_NextSerial = 1;
		playing.Direction = state.GetSpeed() < 0.0f ? -1.0f : 1.0f;

		if (const AnimationClip* clip = state.GetClip())
		{
			Bind(*clip);
			playing.Time = state.GetSpeed() < 0.0f ? clip->GetDuration() : 0.0f;
		}
		for (const BlendPoint& point : state.GetPoints())
		{
			if (point.Clip)
				Bind(*point.Clip);
		}
		if (state.IsBlend() && state.GetSpeed() < 0.0f)
			playing.Time = 1.0f;
		playing.CatchUpFrom = playing.Time;

		playing.Cursors.assign(CursorCount(state), 0);
		return playing;
	}

	void Animator::Push(uint32_t layerIndex, PlayingState state, float fadeSeconds)
	{
		Layer& layer = m_Layers[layerIndex];
		const bool fade = fadeSeconds > 0.0f;
		if (!fade)
		{
			layer.States.clear();
		}
		else if (layer.States.size() >= k_MaxStates || (layer.States.empty() && layerIndex == 0))
		{
			const std::span<const JointPose> current = FreezeSource(layerIndex);
			layer.FrozenPose.assign(current.begin(), current.end());
			layer.States.clear();
			layer.States.emplace_back().Frozen = true;
		}
		else if (layer.States.empty())
		{
			// Above layer 0, nothing playing means the layers below show, so fade in over them.
			layer.States.push_back(MakeState(AnimationState::Clip(nullptr)));
		}

		state.FadeDuration = fade ? fadeSeconds : 0.0f;
		state.FadeElapsed = 0.0f;
		layer.States.push_back(std::move(state));
	}

	void Animator::Play(const AnimationState& state, float fadeSeconds, uint32_t layerIndex)
	{
		if (!m_Skeleton || !LayerAllowed(layerIndex))
			return;

		Layer& layer = EnsureLayer(layerIndex);

		// A script that plays its locomotion every frame would otherwise cut every one-shot short. Stop
		// still cancels one that interrupted nothing, whose way back is the same transparent state.
		if (layer.OneShotPending && layer.Resume.State == state && !IsTransparent(state))
			return;
		layer.OneShotPending = false;

		if (!layer.States.empty() && !layer.States.back().Frozen && layer.States.back().State == state)
		{
			if (!(fadeSeconds > 0.0f) && layer.States.size() > 1)
			{
				layer.States.erase(layer.States.begin(), layer.States.end() - 1);
				layer.States.back().FadeDuration = 0.0f;
			}
			return;
		}

		Push(layerIndex, MakeState(state), fadeSeconds);
	}

	std::span<const JointPose> Animator::FreezeSource(size_t layerIndex)
	{
		// Layer 0 writes straight into m_LocalPoses, which holds the layers above too once they apply.
		if (layerIndex == 0)
			return m_UpperLayersApplied ? m_Layers.front().Pose : m_LocalPoses;

		// Evaluate skips a layer at weight 0 while its states go on playing, so what they have reached
		// is worked out now, over what the layers below it showed.
		Layer& layer = m_Layers[layerIndex];
		if (layer.PoseStale)
		{
			const std::span<const JointPose> base = FreezeSource(0);
			m_Underneath.assign(base.begin(), base.end());
			for (size_t below = 1; below < layerIndex; ++below)
				ApplyLayer(m_Layers[below], m_Underneath);
			EvaluateLayer(layer, m_Underneath, layer.Pose);
			layer.PoseStale = false;
		}
		return layer.Pose;
	}

	void Animator::ApplyLayer(const Layer& layer, std::span<JointPose> poses) const
	{
		if (!(layer.AppliedWeight > 0.0f))
			return;

		for (size_t j = 0; j < poses.size(); ++j)
		{
			const float jointWeight = layer.AppliedWeight * layer.Mask[j];
			if (jointWeight >= 1.0f)
				poses[j] = layer.Pose[j];
			else if (jointWeight > 0.0f)
				BlendJoint(poses[j], layer.Pose[j], jointWeight);
		}
	}

	bool Animator::IsOneShotPlaying(uint32_t layer) const
	{
		return layer < m_Layers.size() && m_Layers[layer].OneShotPending;
	}

	void Animator::PlayOneShot(const AnimationClip* clip, float fadeIn, float fadeOut, uint32_t layerIndex)
	{
		if (!m_Skeleton || !clip || !LayerAllowed(layerIndex))
			return;

		Layer& layer = EnsureLayer(layerIndex);
		if (!layer.OneShotPending)
		{
			const bool playing = !layer.States.empty() && !layer.States.back().Frozen;
			layer.Resume = playing ? layer.States.back() : MakeState(AnimationState::Clip(nullptr));
		}

		layer.OneShotPending = true;
		layer.OneShotClip = clip;
		layer.OneShotFadeOut = std::max(fadeOut, 0.0f);
		Push(layerIndex, MakeState(AnimationState::Clip(clip).SetLoop(false)), fadeIn);
	}

	const Animator::PlayingState* Animator::Current(uint32_t layer) const
	{
		if (layer >= m_Layers.size() || m_Layers[layer].States.empty() || m_Layers[layer].States.back().Frozen)
			return nullptr;
		return &m_Layers[layer].States.back();
	}

	Animator::BlendSpot Animator::Locate(const AnimationState& state) const
	{
		const std::vector<BlendPoint>& points = state.GetPoints();
		const float value = GetFloat(state.GetParameter());
		if (points.empty() || !(value > points.front().Value))
			return {};
		if (!(value < points.back().Value))
			return { points.size() - 1, 0.0f };

		size_t lower = 0;
		while (lower + 2 < points.size() && !(value < points[lower + 1].Value))
			lower++;

		const float span = points[lower + 1].Value - points[lower].Value;
		return { lower, span > 0.0f ? (value - points[lower].Value) / span : 0.0f };
	}

	float Animator::Duration(const AnimationState& state) const
	{
		if (!state.IsBlend())
			return ClipDuration(state.GetClip());

		const BlendSpot spot = Locate(state);
		const std::vector<BlendPoint>& points = state.GetPoints();
		const float lower = ClipDuration(points[spot.Lower].Clip);
		if (!(spot.T > 0.0f))
			return lower;

		// A side without length (no clip, or a one-key pose) has no cycle to lerp towards; mixing in
		// its 0 would speed the other clip up.
		const float upper = ClipDuration(points[spot.Lower + 1].Clip);
		if (!(lower > 0.0f))
			return upper;
		if (!(upper > 0.0f))
			return lower;
		return glm::mix(lower, upper, spot.T);
	}

	const AnimationClip* Animator::GetCurrentClip(uint32_t layer) const
	{
		const PlayingState* current = Current(layer);
		if (!current)
			return nullptr;
		if (!current->State.IsBlend())
			return current->State.GetClip();

		const BlendSpot spot = Locate(current->State);
		return current->State.GetPoints()[spot.T >= 0.5f ? spot.Lower + 1 : spot.Lower].Clip;
	}

	float Animator::GetTime(uint32_t layer) const
	{
		const PlayingState* current = Current(layer);
		if (!current)
			return 0.0f;
		return current->State.IsBlend() ? current->Time * Duration(current->State) : current->Time;
	}

	float Animator::GetNormalizedTime(uint32_t layer) const
	{
		const PlayingState* current = Current(layer);
		if (!current)
			return 0.0f;
		if (current->State.IsBlend())
			return current->Time;

		const float duration = ClipDuration(current->State.GetClip());
		return duration > 0.0f ? current->Time / duration : 0.0f;
	}

	void Animator::SetTime(float seconds, uint32_t layer)
	{
		if (!Current(layer))
			return;

		PlayingState& current = m_Layers[layer].States.back();
		if (!current.State.IsBlend())
		{
			current.Time = Wrap(current, seconds);
			MarkSeek(layer);
			return;
		}

		const float duration = Duration(current.State);
		if (duration > 0.0f)
		{
			current.Time = Wrap(current, seconds / duration);
			MarkSeek(layer);
		}
	}

	void Animator::SetNormalizedTime(float fraction, uint32_t layer)
	{
		if (!Current(layer))
			return;

		PlayingState& current = m_Layers[layer].States.back();
		current.Time = Wrap(current, current.State.IsBlend() ? fraction : fraction * ClipDuration(current.State.GetClip()));
		MarkSeek(layer);
	}

	void Animator::MarkSeek(uint32_t layerIndex)
	{
		Layer& layer = m_Layers[layerIndex];
		PlayingState& current = layer.States.back();
		current.Fresh = true;
		current.CatchUpFrom = current.Time;
		if (layer.EventSerial == current.Serial)
			layer.CloseRangesOnUpdate = true;
	}

	bool Animator::IsFinished(uint32_t layer) const
	{
		const PlayingState* current = Current(layer);
		if (!current || current->State.IsLooping() || IsTransparent(current->State))
			return false;

		const float length = current->State.IsBlend() ? 1.0f : ClipDuration(current->State.GetClip());
		return current->Direction < 0.0f ? current->Time <= 0.0f : current->Time >= length;
	}

	bool Animator::IsFading(uint32_t layer) const
	{
		return layer < m_Layers.size() && m_Layers[layer].States.size() > 1;
	}

	std::vector<AnimatorStateInfo> Animator::GetStates(uint32_t layer) const
	{
		std::vector<AnimatorStateInfo> states;
		if (layer >= m_Layers.size())
			return states;

		states.reserve(m_Layers[layer].States.size());
		for (const PlayingState& state : m_Layers[layer].States)
		{
			AnimatorStateInfo info;
			info.Blend = state.State.IsBlend();
			info.Frozen = state.Frozen;
			info.Looping = state.State.IsLooping();
			info.Weight = FadeWeight(state);
			info.Time = state.Time;
			if (!info.Blend)
			{
				info.Clip = state.State.GetClip();
				const float duration = ClipDuration(info.Clip);
				info.NormalizedTime = duration > 0.0f ? state.Time / duration : 0.0f;
			}
			else
			{
				const BlendSpot spot = Locate(state.State);
				info.Clip = state.State.GetPoints()[spot.T >= 0.5f ? spot.Lower + 1 : spot.Lower].Clip;
				info.Parameter = state.State.GetParameter();
				info.NormalizedTime = state.Time;
			}
			states.push_back(info);
		}
		return states;
	}

	float Animator::FadeWeight(const PlayingState& state) const
	{
		return state.FadeDuration > 0.0f ? std::min(state.FadeElapsed / state.FadeDuration, 1.0f) : 1.0f;
	}

	float Animator::Wrap(const PlayingState& state, float time) const
	{
		const float length = state.State.IsBlend() ? 1.0f : ClipDuration(state.State.GetClip());
		if (!(length > 0.0f))
			return 0.0f;

		if (!state.State.IsLooping())
			return std::clamp(time, 0.0f, length);

		time = std::fmod(time, length);
		return time < 0.0f ? time + length : time;
	}

	void Animator::Advance(PlayingState& state, float deltaTime) const
	{
		// A reload shortened the clip under the state: it goes on from the same point of the new loop
		// instead of lapping through every mark in one step.
		if (!state.State.IsBlend() && state.Time > ClipDuration(state.State.GetClip()))
			state.Time = Wrap(state, state.Time);

		state.PreviousTime = state.Time;
		state.UnwrappedTime = state.Time;
		state.Wrapped = false;
		if (state.Frozen || IsTransparent(state.State))
			return;

		// A zero step leaves the time alone: wrapping a reversed state's start (its duration) to 0
		// would read as a full lap backwards.
		const float step = deltaTime * state.State.GetSpeed();
		if (step == 0.0f)
			return;
		state.Direction = step < 0.0f ? -1.0f : 1.0f;

		// A blend's clips share one phase, which moves at the blended cycle length.
		float length = 1.0f;
		float target = 0.0f;
		if (!state.State.IsBlend())
		{
			length = ClipDuration(state.State.GetClip());
			target = state.Time + step;
		}
		else
		{
			const float cycle = Duration(state.State);
			if (!(cycle > 0.0f))
				return;
			target = state.Time + step / cycle;
		}

		state.Wrapped = state.State.IsLooping() && length > 0.0f && (target >= length || target < 0.0f);
		state.Time = Wrap(state, target);
		state.UnwrappedTime = state.State.IsLooping() ? target : state.Time;
	}

	void Animator::Update(float deltaTime, bool evaluatePose)
	{
		m_Events.clear();
		m_RootMotionDelta = {};
		if (!m_Skeleton)
		{
			// Nothing plays without a skeleton, but the ranges open when it was unbound still end.
			for (uint32_t i = 0; i < m_Layers.size(); ++i)
				CollectEvents(i, m_Layers[i]);
			return;
		}

		SyncSkeleton();
		for (size_t i = 0; i < m_Layers.size(); ++i)
		{
			Layer& layer = m_Layers[i];
			for (PlayingState& state : layer.States)
			{
				Advance(state, deltaTime);
				state.FadeElapsed += std::abs(deltaTime);
			}

			if (layer.OneShotPending && layer.States.empty())
				layer.OneShotPending = false;

			bool returning = false;
			if (layer.OneShotPending)
			{
				Advance(layer.Resume, deltaTime);
				layer.Resume.Fresh = false;

				const PlayingState& top = layer.States.back();
				const bool oneShotOnTop = !top.Frozen && !top.State.IsBlend() && top.State.GetClip() == layer.OneShotClip && !top.State.IsLooping();
				const float remaining = !oneShotOnTop ? 0.0f : top.Direction < 0.0f ? top.Time : ClipDuration(layer.OneShotClip) - top.Time;
				if (!oneShotOnTop || remaining <= layer.OneShotFadeOut)
				{
					layer.OneShotPending = false;
					returning = oneShotOnTop;
				}
			}

			// The one-shot's marks up to this moment fire before the way back takes the events over.
			CollectEvents(static_cast<uint32_t>(i), layer);
			if (returning)
			{
				PlayingState resume = layer.Resume;
				resume.Returning = true;
				// The interrupted state already led this frame (the one-shot was still fading in), so its
				// copy goes on from there instead of firing the same marks again.
				if (layer.EventSerial == resume.Serial)
				{
					resume.PreviousTime = resume.Time;
					resume.UnwrappedTime = resume.Time;
					resume.Wrapped = false;
				}
				layer.States.back().HandedOver = true;
				Push(static_cast<uint32_t>(i), std::move(resume), layer.OneShotFadeOut);
				CollectEvents(static_cast<uint32_t>(i), layer);
			}

			// Whatever lies under the newest state that has fully faded in no longer shows.
			for (size_t s = layer.States.size(); s-- > 1;)
			{
				if (FadeWeight(layer.States[s]) >= 1.0f)
				{
					layer.States.erase(layer.States.begin(), layer.States.begin() + static_cast<std::ptrdiff_t>(s));
					break;
				}
			}

			for (PlayingState& state : layer.States)
				state.Fresh = false;
		}

		CollectRootMotion();
		if (evaluatePose)
			Evaluate();
	}

	Animator::PlayingState* Animator::Dominant(Layer& layer) const
	{
		if (layer.States.empty())
			return nullptr;
		if (layer.States.back().Returning)
			return &layer.States.back();

		// A state's share of the fold is its weight times what every state above leaves through.
		// Visited newest first, so a tie goes to the incoming state.
		PlayingState* dominant = nullptr;
		float largest = -1.0f;
		float through = 1.0f;
		for (size_t i = layer.States.size(); i-- > 0;)
		{
			const float weight = i == 0 ? 1.0f : FadeWeight(layer.States[i]);
			const float share = layer.States[i].HandedOver ? 0.0f : weight * through;
			if (share > largest)
			{
				dominant = &layer.States[i];
				largest = share;
			}
			through *= 1.0f - weight;
			if (!(through > 0.0f))
				break;
		}
		return dominant;
	}

	void Animator::CollectEvents(uint32_t layerIndex, Layer& layer)
	{
		if (layer.CloseRangesOnUpdate)
		{
			CloseRanges(layerIndex, layer);
			layer.CloseRangesOnUpdate = false;
		}

		PlayingState* dominant = layerIndex == 0 || layer.Settings.GetWeight() >= 0.5f ? Dominant(layer) : nullptr;

		const AnimationClip* clip = nullptr;
		float timeScale = 1.0f;
		if (dominant && !dominant->Frozen)
		{
			if (!dominant->State.IsBlend())
			{
				clip = dominant->State.GetClip();
			}
			else
			{
				const BlendSpot spot = Locate(dominant->State);
				clip = dominant->State.GetPoints()[spot.T >= 0.5f ? spot.Lower + 1 : spot.Lower].Clip;
				timeScale = ClipDuration(clip);
			}
		}

		const uint32_t serial = clip ? dominant->Serial : 0;
		if (serial != layer.EventSerial || clip != layer.EventClip)
		{
			CloseRanges(layerIndex, layer);
			layer.EventSerial = serial;
			layer.EventClip = clip;
			layer.EventRevision = clip ? clip->GetEventRevision() : 0;
		}

		if (!clip)
			return;

		// The clip's events changed under it (a reload, ClearEvents): a range whose event is gone, or
		// whose new span no longer holds the playhead, ends now.
		if (clip->GetEventRevision() != layer.EventRevision)
		{
			layer.EventRevision = clip->GetEventRevision();
			const std::vector<AnimationClipEvent>& events = clip->GetEvents();
			const float time = dominant->Time * timeScale;
			std::erase_if(layer.OpenRanges, [&](const OpenRange& range)
			{
				const bool same = range.Event < events.size() && events[range.Event].Range && events[range.Event].Name == range.Name;
				const bool kept = same && time >= events[range.Event].Time && time <= events[range.Event].EndTime;
				if (!kept)
					m_Events.push_back({ range.Name, same ? events[range.Event].EndTime : range.EndTime, AnimationEventType::RangeEnd, range.Clip, layerIndex, range.Payload });
				return !kept;
			});
		}

		const bool forward = dominant->Direction >= 0.0f;
		float from = dominant->PreviousTime * timeScale;
		bool inclusive = dominant->Fresh;
		// A one-shot that faded in catches up on the marks it crossed before it took over; a loop
		// doesn't, or a cross-fade would replay footsteps the outgoing clip already fired.
		if (!dominant->Led && !dominant->State.IsLooping())
		{
			from = dominant->CatchUpFrom * timeScale;
			inclusive = true;
		}
		dominant->Led = true;
		if (layer.OneShotPending && layer.Resume.Serial == dominant->Serial)
			layer.Resume.Led = true;

		if (!clip->GetEventMarks().empty())
			FireMarks(layerIndex, layer, *clip, from, dominant->Time * timeScale, inclusive, forward, dominant->Wrapped);
	}

	void Animator::FireMarks(uint32_t layerIndex, Layer& layer, const AnimationClip& clip, float from, float to, bool inclusive, bool forward, bool wrapped)
	{
		const std::vector<AnimationClip::EventMark>& marks = clip.GetEventMarks();
		const float duration = clip.GetDuration();

		// Marks are sorted by time, so each pass binary-searches where it starts.
		// (lo, hi] in order, or [lo, hi] when lo itself counts.
		auto ascending = [&](float lo, float hi, bool fromLo)
		{
			auto it = std::partition_point(marks.begin(), marks.end(), [&](const AnimationClip::EventMark& mark) { return fromLo ? mark.Time < lo : mark.Time <= lo; });
			for (; it != marks.end() && it->Time <= hi; ++it)
				Fire(layerIndex, layer, clip, *it, true);
		};
		// [lo, hi) in reverse, or [lo, hi] when hi itself counts.
		auto descending = [&](float lo, float hi, bool fromHi)
		{
			auto it = std::partition_point(marks.begin(), marks.end(), [&](const AnimationClip::EventMark& mark) { return fromHi ? mark.Time <= hi : mark.Time < hi; });
			while (it != marks.begin() && std::prev(it)->Time >= lo)
			{
				--it;
				Fire(layerIndex, layer, clip, *it, false);
			}
		};

		// A wrap is a lap through the clip's end, even when the step went a full lap or more and
		// came back past where it started.
		if (forward)
		{
			if (!wrapped)
			{
				ascending(from, to, inclusive);
			}
			else
			{
				ascending(from, duration, inclusive);
				ascending(0.0f, to, true);
			}
		}
		else
		{
			if (!wrapped)
			{
				descending(to, from, inclusive);
			}
			else
			{
				descending(0.0f, from, inclusive);
				descending(to, duration, true);
			}
		}
	}

	void Animator::Fire(uint32_t layerIndex, Layer& layer, const AnimationClip& clip, const AnimationClip::EventMark& mark, bool forward)
	{
		// Played backwards, a range is entered at its end and left at its start.
		AnimationEventType type = mark.Type;
		if (!forward && type != AnimationEventType::Instant)
			type = type == AnimationEventType::RangeBegin ? AnimationEventType::RangeEnd : AnimationEventType::RangeBegin;

		// Names are interned, so the same name is the same pointer.
		const auto open = std::find_if(layer.OpenRanges.begin(), layer.OpenRanges.end(), [&](const OpenRange& range)
		{
			return range.Clip == &clip && range.Event == mark.Event && range.Name.data() == mark.Name.data();
		});
		if (type == AnimationEventType::RangeBegin)
		{
			if (open != layer.OpenRanges.end())
				return;
			const AnimationClipEvent& event = clip.GetEvents()[mark.Event];
			layer.OpenRanges.push_back({ &clip, mark.Event, mark.Name, forward ? event.EndTime : event.Time, mark.Payload });
		}
		else if (type == AnimationEventType::RangeEnd)
		{
			if (open == layer.OpenRanges.end())
				return;
			layer.OpenRanges.erase(open);
		}

		m_Events.push_back({ mark.Name, mark.Time, type, &clip, layerIndex, mark.Payload });
	}

	void Animator::CloseRanges(uint32_t layerIndex, Layer& layer)
	{
		for (const OpenRange& range : layer.OpenRanges)
			m_Events.push_back({ range.Name, range.EndTime, AnimationEventType::RangeEnd, range.Clip, layerIndex, range.Payload });
		layer.OpenRanges.clear();
	}

	void Animator::ForEachEventThisFrame(const std::function<void(const AnimationEvent&)>& fn) const
	{
		for (const AnimationEvent& event : m_Events)
			fn(event);
	}

	bool Animator::IsEventActive(std::string_view name) const
	{
		for (const Layer& layer : m_Layers)
		{
			for (const OpenRange& range : layer.OpenRanges)
			{
				if (range.Name == name)
					return true;
			}
		}
		return false;
	}

	std::vector<AnimationEvent> Animator::GetOpenRangeEnds() const
	{
		std::vector<AnimationEvent> ends;
		for (uint32_t i = 0; i < m_Layers.size(); ++i)
		{
			for (const OpenRange& range : m_Layers[i].OpenRanges)
				ends.push_back({ range.Name, range.EndTime, AnimationEventType::RangeEnd, range.Clip, i, range.Payload });
		}
		return ends;
	}

	void Animator::Evaluate()
	{
		if (PrepareEvaluate())
			EvaluatePrepared();
	}

	bool Animator::LayerSampled(const Layer& layer, size_t index) const
	{
		if (index == 0)
			return true;

		const float weight = std::clamp(layer.Settings.GetWeight(), 0.0f, 1.0f);
		return weight > 0.0f && !layer.States.empty() && !(layer.States.size() == 1 && !layer.States[0].Frozen && IsTransparent(layer.States[0].State));
	}

	bool Animator::PrepareEvaluate()
	{
		if (!m_Skeleton)
			return false;

		SyncSkeleton();
		for (size_t i = 0; i < m_Layers.size(); ++i)
		{
			Layer& layer = m_Layers[i];
			if (!LayerSampled(layer, i))
				continue;
			for (PlayingState& state : layer.States)
				PrepareState(state);
		}
		return true;
	}

	void Animator::PrepareState(PlayingState& state)
	{
		if (state.Frozen)
			return;

		// A model reload can change a playing clip's channels. Cursors are only search hints.
		const size_t cursorCount = CursorCount(state.State);
		if (state.Cursors.size() != cursorCount)
			state.Cursors.assign(cursorCount, 0);

		std::vector<BindingSlot>& slots = state.Bindings.Slots;
		if (!state.State.IsBlend())
		{
			if (slots.size() != 1)
				slots.assign(1, {});
			if (const AnimationClip* clip = state.State.GetClip())
				BindCached(*clip, slots[0]);
			return;
		}

		const std::vector<BlendPoint>& points = state.State.GetPoints();
		if (slots.size() != points.size())
			slots.assign(points.size(), {});
		for (size_t i = 0; i < points.size(); ++i)
		{
			if (points[i].Clip)
				BindCached(*points[i].Clip, slots[i]);
		}
	}

	void Animator::EvaluatePrepared()
	{
		DE_CORE_ASSERT(m_Skeleton && m_Skeleton->GetRevision() == m_SkeletonRevision, "Animator::EvaluatePrepared needs PrepareEvaluate first");

		EvaluateLayer(m_Layers.front(), m_RestPoses, m_LocalPoses);
		m_UpperLayersApplied = false;

		for (size_t i = 1; i < m_Layers.size(); ++i)
		{
			Layer& layer = m_Layers[i];
			layer.AppliedWeight = 0.0f;
			layer.PoseStale = true;
			if (!LayerSampled(layer, i))
				continue;
			const float weight = std::clamp(layer.Settings.GetWeight(), 0.0f, 1.0f);

			if (!m_UpperLayersApplied)
			{
				m_Layers.front().Pose = m_LocalPoses;
				m_UpperLayersApplied = true;
			}

			EvaluateLayer(layer, m_LocalPoses, layer.Pose);
			layer.AppliedWeight = weight;
			layer.PoseStale = false;
			ApplyLayer(layer, m_LocalPoses);
		}

		m_Skeleton->ComputeGlobalTransforms(m_LocalPoses, m_Globals);
		m_Skeleton->ComputeSkinningPalette(m_Globals, m_Palette);
	}

	void Animator::EvaluateLayer(Layer& layer, std::span<const JointPose> underneath, std::span<JointPose> out)
	{
		if (layer.States.empty())
		{
			std::copy(underneath.begin(), underneath.end(), out.begin());
			return;
		}

		Sample(layer, layer.States.front(), underneath, out);
		for (size_t i = 1; i < layer.States.size(); ++i)
		{
			Sample(layer, layer.States[i], underneath, m_Scratch);
			BlendPoses(out, m_Scratch, FadeWeight(layer.States[i]));
		}
	}

	void Animator::Sample(const Layer& layer, PlayingState& state, std::span<const JointPose> underneath, std::span<JointPose> out)
	{
		if (state.Frozen)
		{
			std::copy(layer.FrozenPose.begin(), layer.FrozenPose.end(), out.begin());
			return;
		}

		// Joints the clip leaves alone keep the pose from below.
		std::copy(underneath.begin(), underneath.end(), out.begin());

		PrepareState(state);

		// Joints outside an upper layer's mask never show, so their channels aren't sampled.
		const float* mask = &layer != &m_Layers.front() && layer.Mask.size() == out.size() ? layer.Mask.data() : nullptr;
		const std::vector<BindingSlot>& slots = state.Bindings.Slots;

		if (!state.State.IsBlend())
		{
			if (const AnimationClip* clip = state.State.GetClip())
				SampleClip(*clip, *slots[0].Binding, state.Time, state.Cursors.data(), out, mask);
			return;
		}

		const std::vector<BlendPoint>& points = state.State.GetPoints();
		const BlendSpot spot = Locate(state.State);

		uint32_t* cursors = state.Cursors.data();
		for (size_t i = 0; i < spot.Lower; ++i)
			cursors += points[i].Clip ? points[i].Clip->GetChannels().size() * 3 : 0;

		const BlendPoint& lower = points[spot.Lower];
		if (lower.Clip)
			SampleClip(*lower.Clip, *slots[spot.Lower].Binding, state.Time * lower.Clip->GetDuration(), cursors, out, mask);
		if (!(spot.T > 0.0f))
			return;

		const BlendPoint& upper = points[spot.Lower + 1];
		std::copy(underneath.begin(), underneath.end(), m_BlendScratch.begin());
		if (upper.Clip)
			SampleClip(*upper.Clip, *slots[spot.Lower + 1].Binding, state.Time * upper.Clip->GetDuration(), cursors + (lower.Clip ? lower.Clip->GetChannels().size() * 3 : 0), m_BlendScratch, mask);
		BlendPoses(out, m_BlendScratch, spot.T);
	}

	void Animator::SampleClip(const AnimationClip& clip, const ClipBinding& clipBinding, float time, uint32_t* cursors, std::span<JointPose> out, const float* mask)
	{
		const std::vector<AnimationChannel>& channels = clip.GetChannels();
		for (size_t c = 0; c < channels.size(); ++c)
		{
			const ChannelBinding& binding = clipBinding.Channels[c];
			if (binding.Joint == Skeleton::k_InvalidJoint || (mask && !(mask[binding.Joint] > 0.0f)))
				continue;

			const AnimationChannel& channel = channels[c];
			uint32_t* channelCursors = cursors + c * 3;
			JointPose& pose = out[binding.Joint];

			if (binding.UseTranslation && !channel.Translation.IsEmpty())
				pose.Translation = binding.TranslationOffset + SampleTrack(channel.Translation, time, channelCursors[0], MixVec3) * binding.TranslationScale;
			if (!channel.Rotation.IsEmpty())
				pose.Rotation = SampleTrack(channel.Rotation, time, channelCursors[1], MixQuat);
			if (binding.UseScale && !channel.Scale.IsEmpty())
				pose.Scale = SampleTrack(channel.Scale, time, channelCursors[2], MixVec3);
		}

		if (m_RootMotion != RootMotionMode::Off && clipBinding.RootChannel >= 0)
		{
			const int32_t root = clipBinding.Channels[clipBinding.RootChannel].Joint;
			if (!mask || mask[root] > 0.0f)
				HoldRoot(clipBinding, out[root]);
		}
	}

	const Animator::ClipBinding& Animator::BindCached(const AnimationClip& clip, BindingSlot& slot)
	{
		if (slot.Binding && slot.ClipId == clip.GetId() && slot.Epoch == m_BindingEpoch)
			return *slot.Binding;

		const ClipBinding& binding = Bind(clip);
		slot = { clip.GetId(), m_BindingEpoch, &binding };
		return binding;
	}

	const Animator::ClipBinding& Animator::Bind(const AnimationClip& clip)
	{
		auto [it, inserted] = m_Bindings.try_emplace(clip.GetId());
		ClipBinding& binding = it->second;
		if (!inserted)
			return binding;

		DE_CORE_ASSERT(!Internal::Jobs::InParallelRegion(), "Animator: a clip was bound inside the parallel pass; PrepareEvaluate binds first");

		const std::vector<AnimationChannel>& channels = clip.GetChannels();
		const std::vector<Joint>& joints = m_Skeleton->GetJoints();
		binding.Channels.resize(channels.size());

		size_t bound = 0;
		for (size_t c = 0; c < channels.size(); ++c)
		{
			const int32_t joint = m_Skeleton->FindJoint(channels[c].JointName);
			binding.Channels[c].Joint = joint;
			if (joint != Skeleton::k_InvalidJoint)
				bound++;
		}

		if (bound == 0 && !channels.empty())
			DE_CORE_WARN("Animator: clip '{}' animates no joint of this skeleton, so it plays as the rest pose", clip.GetName());

		const Skeleton* source = clip.GetSourceSkeleton();
		if (!source || source == m_Skeleton)
		{
			BindRootMotion(clip, binding);
			return binding;
		}

		// Exporters key a still root at its rest offset, which must not take the hips' motion away.
		std::vector<bool> moving(joints.size(), false);
		for (size_t c = 0; c < channels.size(); ++c)
		{
			const int32_t joint = binding.Channels[c].Joint;
			if (joint == Skeleton::k_InvalidJoint)
				continue;
			const int32_t sourceJoint = source->FindJoint(channels[c].JointName);
			if (sourceJoint == Skeleton::k_InvalidJoint || TranslationMoves(channels[c].Translation, source->GetJoint(sourceJoint).RestPose.Translation))
				moving[joint] = true;
		}

		for (size_t c = 0; c < channels.size(); ++c)
		{
			ChannelBinding& channel = binding.Channels[c];
			if (channel.Joint == Skeleton::k_InvalidJoint)
				continue;

			channel.UseScale = false;

			bool rootMost = true;
			for (int32_t parent = joints[channel.Joint].Parent; parent >= 0; parent = joints[parent].Parent)
			{
				if (moving[parent])
				{
					rootMost = false;
					break;
				}
			}

			if (!rootMost)
			{
				channel.UseTranslation = false;
				continue;
			}

			const int32_t sourceJoint = source->FindJoint(channels[c].JointName);
			if (sourceJoint == Skeleton::k_InvalidJoint)
				continue;

			const Joint& from = source->GetJoint(sourceJoint);
			const float ratio = RestOffsetRatio(from, joints[channel.Joint]);
			channel.TranslationScale = ratio;
			channel.TranslationOffset = joints[channel.Joint].RestPose.Translation - from.RestPose.Translation * ratio;
		}

		BindRootMotion(clip, binding);
		return binding;
	}

	void Animator::BindRootMotion(const AnimationClip& clip, ClipBinding& binding) const
	{
		const std::vector<AnimationChannel>& channels = clip.GetChannels();
		const Skeleton* source = clip.GetSourceSkeleton();
		const bool retargeted = source && source != m_Skeleton;
		const int32_t named = m_RootMotionJoint.empty() ? Skeleton::k_InvalidJoint : m_Skeleton->FindJoint(m_RootMotionJoint);

		int32_t rootJoint = Skeleton::k_InvalidJoint;
		for (size_t c = 0; c < channels.size(); ++c)
		{
			const ChannelBinding& channel = binding.Channels[c];
			if (channel.Joint == Skeleton::k_InvalidJoint)
				continue;

			bool candidate = false;
			if (!m_RootMotionJoint.empty())
			{
				candidate = channel.Joint == named;
			}
			else if (channel.UseTranslation)
			{
				const int32_t sourceJoint = retargeted ? source->FindJoint(channels[c].JointName) : Skeleton::k_InvalidJoint;
				const JointPose& rest = sourceJoint != Skeleton::k_InvalidJoint ? source->GetJoint(sourceJoint).RestPose : m_Skeleton->GetJoint(channel.Joint).RestPose;
				candidate = TranslationMoves(channels[c].Translation, rest.Translation);
			}

			// Parents come first, so the smallest index is the root-most.
			if (candidate && (binding.RootChannel < 0 || channel.Joint < rootJoint))
			{
				binding.RootChannel = static_cast<int32_t>(c);
				rootJoint = channel.Joint;
			}
		}

		if (!m_RootMotionJoint.empty() && named == Skeleton::k_InvalidJoint)
		{
			static bool s_Warned = false;
			if (!s_Warned)
			{
				DE_CORE_WARN("Animator: root-motion joint '{}' isn't in the skeleton, so no clip moves the model", m_RootMotionJoint);
				s_Warned = true;
			}
		}

		if (binding.RootChannel < 0)
			return;

		for (size_t c = 0; c < channels.size(); ++c)
		{
			const int32_t joint = binding.Channels[c].Joint;
			if (joint == Skeleton::k_InvalidJoint || joint >= rootJoint)
				continue;

			bool ancestor = false;
			for (int32_t up = m_Skeleton->GetJoint(rootJoint).Parent; up >= 0 && !ancestor; up = m_Skeleton->GetJoint(up).Parent)
				ancestor = up == joint;
			if (!ancestor || !AnimatesJoint(channels[c], binding.Channels[c].UseTranslation, m_Skeleton->GetJoint(joint).RestPose))
				continue;

			static bool s_Warned = false;
			if (!s_Warned)
			{
				DE_CORE_WARN("Animator: clip '{}' animates '{}' above its root-motion joint; root motion takes it at rest, so its keys stay in the pose", clip.GetName(), channels[c].JointName);
				s_Warned = true;
			}
			break;
		}

		const int32_t parent = m_Skeleton->GetJoint(rootJoint).Parent;
		binding.RootParent = m_Skeleton->GetRootTransform();
		if (parent >= 0)
			binding.RootParent = binding.RootParent * m_Skeleton->GetRestGlobalTransforms()[parent];
		binding.RootParentInverse = glm::inverse(binding.RootParent);
		binding.RootParentRotation = RotationOf(binding.RootParent);
		RootModelPose(binding, RootLocalAt(clip, binding, 0.0f), binding.RootStartPosition, binding.RootStartRotation);
	}

	JointPose Animator::RootLocalAt(const AnimationClip& clip, const ClipBinding& binding, float time) const
	{
		const ChannelBinding& channelBinding = binding.Channels[binding.RootChannel];
		const AnimationChannel& channel = clip.GetChannels()[binding.RootChannel];

		JointPose pose = m_Skeleton->GetJoint(channelBinding.Joint).RestPose;
		uint32_t cursor = 0;
		if (channelBinding.UseTranslation && !channel.Translation.IsEmpty())
			pose.Translation = channelBinding.TranslationOffset + SampleTrack(channel.Translation, time, cursor, MixVec3) * channelBinding.TranslationScale;
		cursor = 0;
		if (!channel.Rotation.IsEmpty())
			pose.Rotation = SampleTrack(channel.Rotation, time, cursor, MixQuat);
		return pose;
	}

	void Animator::RootModelPose(const ClipBinding& binding, const JointPose& local, glm::vec3& position, glm::quat& rotation)
	{
		position = glm::vec3(binding.RootParent * glm::vec4(local.Translation, 1.0f));
		rotation = glm::normalize(binding.RootParentRotation * local.Rotation);
	}

	Animator::RootFrame Animator::MotionFrame(const ClipBinding& binding, const glm::vec3& position, const glm::quat& rotation) const
	{
		const glm::quat turned = glm::normalize(rotation * glm::inverse(binding.RootStartRotation));
		if (m_RootMotion == RootMotionMode::Full)
			return { position, turned };
		return { glm::vec3(position.x, 0.0f, position.z), Yaw(turned) };
	}

	Animator::RootFrame Animator::RootFrameAt(const AnimationClip& clip, const ClipBinding& binding, float time) const
	{
		glm::vec3 position;
		glm::quat rotation;
		RootModelPose(binding, RootLocalAt(clip, binding, time), position, rotation);
		return MotionFrame(binding, position, rotation);
	}

	void Animator::HoldRoot(const ClipBinding& binding, JointPose& pose) const
	{
		glm::vec3 position;
		glm::quat rotation;
		RootModelPose(binding, pose, position, rotation);

		const RootFrame frame = MotionFrame(binding, position, rotation);
		const RootFrame start = MotionFrame(binding, binding.RootStartPosition, binding.RootStartRotation);
		const glm::quat undo = glm::inverse(frame.Rotation);
		const glm::vec3 held = start.Position + undo * (position - frame.Position);

		pose.Translation = glm::vec3(binding.RootParentInverse * glm::vec4(held, 1.0f));
		pose.Rotation = glm::normalize(glm::inverse(binding.RootParentRotation) * (undo * rotation));
	}

	RootMotionDelta Animator::SegmentMotion(const AnimationClip& clip, const ClipBinding& binding, float from, float to) const
	{
		// The model moves so the held root follows the clip's: by the root's travel seen from where
		// it stood, turning about the held position rather than the model's origin.
		const RootFrame a = RootFrameAt(clip, binding, from);
		const RootFrame b = RootFrameAt(clip, binding, to);
		const RootFrame start = MotionFrame(binding, binding.RootStartPosition, binding.RootStartRotation);
		const glm::quat undo = glm::inverse(a.Rotation);

		RootMotionDelta delta;
		delta.Rotation = glm::normalize(undo * b.Rotation);
		delta.Translation = undo * (b.Position - a.Position) + start.Position - delta.Rotation * start.Position;
		return delta;
	}

	RootMotionDelta Animator::ClipMotion(const AnimationClip& clip, float from, float to, bool looping)
	{
		const ClipBinding& binding = Bind(clip);
		if (binding.RootChannel < 0 || from == to)
			return {};

		const float length = clip.GetDuration();
		if (!looping || !(length > 0.0f) || (to >= 0.0f && to <= length))
			return SegmentMotion(clip, binding, from, std::clamp(to, 0.0f, std::max(length, 0.0f)));

		const bool forward = to > length;
		const float laps = std::floor(to / length);
		const float remainder = std::clamp(to - laps * length, 0.0f, length);
		const float edge = forward ? length : 0.0f;
		const float other = forward ? 0.0f : length;

		RootMotionDelta delta = SegmentMotion(clip, binding, from, edge);
		const uint32_t whole = static_cast<uint32_t>(std::min(std::abs(laps) - 1.0f, 64.0f));
		if (whole > 0)
		{
			const RootMotionDelta lap = SegmentMotion(clip, binding, other, edge);
			for (uint32_t i = 0; i < whole; ++i)
				delta = Compose(delta, lap);
		}
		return Compose(delta, SegmentMotion(clip, binding, other, remainder));
	}

	RootMotionDelta Animator::StateMotion(const PlayingState& state)
	{
		if (state.Frozen || IsTransparent(state.State))
			return {};

		const bool looping = state.State.IsLooping();
		if (!state.State.IsBlend())
			return ClipMotion(*state.State.GetClip(), state.PreviousTime, state.UnwrappedTime, looping);

		// A blend's clips share its phase, each over its own length.
		auto side = [&](const AnimationClip* clip)
		{
			return clip ? ClipMotion(*clip, state.PreviousTime * clip->GetDuration(), state.UnwrappedTime * clip->GetDuration(), looping) : RootMotionDelta();
		};

		const std::vector<BlendPoint>& points = state.State.GetPoints();
		const BlendSpot spot = Locate(state.State);
		const RootMotionDelta lower = side(points[spot.Lower].Clip);
		if (!(spot.T > 0.0f))
			return lower;
		return MixMotion(lower, side(points[spot.Lower + 1].Clip), spot.T);
	}

	void Animator::CollectRootMotion()
	{
		m_RootMotionDelta = {};
		if (m_RootMotion == RootMotionMode::Off)
			return;

		const Layer& layer = m_Layers.front();
		for (size_t i = 0; i < layer.States.size(); ++i)
		{
			const PlayingState& state = layer.States[i];
			const float weight = i == 0 ? 1.0f : FadeWeight(state);
			if (!(weight > 0.0f))
				continue;

			const RootMotionDelta motion = StateMotion(state);
			m_RootMotionDelta = weight >= 1.0f ? motion : MixMotion(m_RootMotionDelta, motion, weight);
		}
	}

	void Animator::BlendGlobalTransforms(std::span<const glm::mat4> globals, std::span<const float> weights)
	{
		if (!m_Skeleton)
			return;

		const size_t count = m_Skeleton->GetJointCount();
		if (globals.size() < count || weights.size() < count || m_LocalPoses.size() < count || m_Globals.size() < count)
			return;

		const std::vector<Joint>& joints = m_Skeleton->GetJoints();
		for (size_t i = 0; i < count; ++i)
		{
			const float weight = weights[i];
			if (weight >= 1.0f)
			{
				m_Globals[i] = globals[i];
				continue;
			}

			const int32_t parent = joints[i].Parent;
			const glm::mat4 local = m_LocalPoses[i].ToMatrix();
			const glm::mat4 posed = parent < 0 ? local : m_Globals[parent] * local;
			if (!(weight > 0.0f))
			{
				m_Globals[i] = posed;
				continue;
			}

			JointPose from = DecomposePose(posed);
			const JointPose to = DecomposePose(globals[i]);
			from.Translation = glm::mix(from.Translation, to.Translation, weight);
			from.Rotation = glm::slerp(from.Rotation, to.Rotation, weight);
			from.Scale = glm::mix(from.Scale, to.Scale, weight);
			m_Globals[i] = from.ToMatrix();
		}

		m_Skeleton->ComputeSkinningPalette(m_Globals, m_Palette);
	}

	glm::mat4 Animator::GetJointTransform(int32_t joint) const
	{
		if (!m_Skeleton || joint < 0 || static_cast<size_t>(joint) >= m_Globals.size())
			return glm::mat4(1.0f);

		return m_Skeleton->GetRootTransform() * m_Globals[joint];
	}

}
