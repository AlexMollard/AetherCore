// Animation clip sampling compute shader.
// 
// Samples animation keyframes and computes TRS values for all animators.
// Results are stored per-animator for later use by skeleton evaluation.
//
// Input:
//   - Animation database (clips, channels, times, values)
//   - Animator state (clip index, time, playback speed)
// Output:
//   - Per-animator TRS samples (translation, rotation as quat, scale)

// The pure sampling functions below also compile in ModelPoseTests.cpp, which
// checks the actual native implementation against the portable model evaluator.
#ifndef __cplusplus
#include "include/AnimationContracts.slangh"

[[vk::push_constant]] AnimationSamplePush pc;
#endif

// ─────────────────────────────────────────────────────────────────────────────

// Find bracketing keyframes for time t in sorted times array.
struct Bracket
{
    uint lo;
    uint hi;
    float alpha;
};

Bracket FindBracket(uint timesOffset, uint count, float t, float* allTimes)
{
    Bracket result;
    result.lo = 0;
    result.hi = 0;
    result.alpha = 0.0f;

    if (count == 0)
        return result;

    float firstTime = allTimes[timesOffset];
    if (t <= firstTime)
        return result;

    float lastTime = allTimes[timesOffset + count - 1];
    if (t >= lastTime)
    {
        result.lo = count - 1;
        result.hi = count - 1;
        result.alpha = 1.0f;
        return result;
    }

    uint lo = 0u;
    uint hi = count - 1u;
    while (lo < hi - 1u)
    {
        uint mid = (lo + hi) >> 1u;
        float midTime = allTimes[timesOffset + mid];
        if (t >= midTime)
            lo = mid;
        else
            hi = mid;
    }

    result.lo = lo;
    result.hi = hi;
    float t0 = allTimes[timesOffset + lo];
    float t1 = allTimes[timesOffset + hi];
    float range = t1 - t0;
    result.alpha = (range > 0.0f) ? (t - t0) / range : 0.0f;
    return result;
}

float4 NormalizeSampleRotation(float4 q)
{
    float magnitude = max(max(abs(q.x), abs(q.y)), max(abs(q.z), abs(q.w)));
    return magnitude == 0.0f ? float4(0.0f, 0.0f, 0.0f, 1.0f) : normalize(q / magnitude);
}

// Nlerp two quaternions (in xyzw format as float4).
// Faster approximation of Slerp - visually equivalent for typical animation
// keyframe density, avoids acos/sin/divide.
float4 Nlerp(float4 q1, float4 q2, float t)
{
    if (dot(q1, q2) < 0.0f)
        q2 = -q2;
    return NormalizeSampleRotation(lerp(q1, q2, t));
}

float4 SampleChannelValue(GpuChannel channel, float animTime, float* times, float4* values)
{
    const uint valueBase = channel.valuesOffset / 16u;

    // Cubic values are stored as [in tangent, value, out tangent] per key.
    const bool cubic = channel.interpolation == 2u;
    if (channel.timesCount == 0u)
    {
        return float4(0.0f);
    }
    if (channel.timesCount == 1u)
    {
        return values[valueBase + (cubic ? 1u : 0u)];
    }

    Bracket bracket = FindBracket(channel.timesOffset / 4u, channel.timesCount, animTime, times);
    if (cubic)
    {
        float4 start = values[valueBase + bracket.lo * 3u + 1u];
        if (bracket.lo == bracket.hi)
        {
            return start;
        }
        float4 end = values[valueBase + bracket.hi * 3u + 1u];
        float interval = times[channel.timesOffset / 4u + bracket.hi] - times[channel.timesOffset / 4u + bracket.lo];
        float alpha = bracket.alpha;
        float squared = alpha * alpha;
        float cubed = squared * alpha;
        return (2.0f * cubed - 3.0f * squared + 1.0f) * start
            + (cubed - 2.0f * squared + alpha) * interval * values[valueBase + bracket.lo * 3u + 2u]
            + (-2.0f * cubed + 3.0f * squared) * end
            + (cubed - squared) * interval * values[valueBase + bracket.hi * 3u];
    }
    if (channel.interpolation == 1u)
    {
        return values[valueBase + bracket.lo];
    }
    return lerp(values[valueBase + bracket.lo], values[valueBase + bracket.hi], bracket.alpha);
}

float4 SampleRotation(GpuChannel channel, float animTime, float* times, float4* values)
{
    const uint valueBase = channel.valuesOffset / 16u;
    if (channel.interpolation != 0u || channel.timesCount <= 1u)
    {
        return NormalizeSampleRotation(SampleChannelValue(channel, animTime, times, values));
    }
    Bracket bracket = FindBracket(channel.timesOffset / 4u, channel.timesCount, animTime, times);
    return Nlerp(values[valueBase + bracket.lo], values[valueBase + bracket.hi], bracket.alpha);
}

#ifndef __cplusplus
// Samples every channel of the entry's clip into the poses. weight 1 overwrites; below 1 the
// sample is blended over what is already there (a crossfade's outgoing clip over the new one).
// Nodes a layer's clip does not animate, or its mask leaves out, keep what is there. In a fading
// clip they are at their bind pose, which is how the clip looked while it played.
void SampleClip(AnimatorSampleJob job, AnimationBlendEntry entry, SampledNodePose* poses)
{
    GpuClip clip = job.clips.Ptr()[entry.clipIndex];
    GpuChannel* channels = job.channels.Ptr();
    float* times = job.times.Ptr();
    float4* values = job.values.Ptr();
    uint* mask = entry.mask.Ptr();
    const float animTime = entry.time;
    const float weight = entry.weight;
    const bool overwrite = weight >= 1.0f;

    for (uint chIdx = 0u; chIdx < clip.channelCount; ++chIdx)
    {
        GpuChannel channel = channels[clip.channelOffset + chIdx];

        uint nodeIdx = channel.nodeIndex;
        if (nodeIdx >= job.nodeCount)
            continue;
        if (entry.maskWords != 0u)
        {
            const uint word = nodeIdx >> 5u;
            if (word >= entry.maskWords)
                continue;
            if (((mask[word] >> (nodeIdx & 31u)) & 1u) == 0u)
                continue;
        }

        uint animPath = channel.animPath;
        uint poseIdx = job.nodePoseOffset + nodeIdx;

        if (animPath == 0u)  // Translation
        {
            float4 sampled = SampleChannelValue(channel, animTime, times, values);
            poses[poseIdx].translation.xyz = overwrite ? sampled.xyz : lerp(poses[poseIdx].translation.xyz, sampled.xyz, weight);
        }
        else if (animPath == 1u)  // Rotation
        {
            float4 sampled = SampleRotation(channel, animTime, times, values);
            poses[poseIdx].rotation = overwrite ? sampled : Nlerp(poses[poseIdx].rotation, sampled, weight);
        }
        else if (animPath == 2u)  // Scale
        {
            float4 sampled = SampleChannelValue(channel, animTime, times, values);
            poses[poseIdx].scale = overwrite ? sampled : lerp(poses[poseIdx].scale, sampled, weight);
        }
        // translation.w is otherwise unused (0): it notes which paths this fade has written.
        if (entry.fade != 0u && animPath <= 2u)
            poses[poseIdx].translation.w = float(uint(poses[poseIdx].translation.w) | (1u << animPath));
    }

    if (entry.fade == 0u)
        return;
    for (uint node = 0u; node < job.nodeCount; ++node)
    {
        SampledNodePose pose = poses[job.nodePoseOffset + node];
        const uint written = uint(pose.translation.w);
        if ((written & 1u) == 0u)
            pose.translation.xyz = lerp(pose.translation.xyz, job.bindTranslations.Load(node).xyz, weight);
        if ((written & 2u) == 0u)
            pose.rotation = Nlerp(pose.rotation, SafeNormalize(job.bindRotations.Load(node)), weight);
        if ((written & 4u) == 0u)
            pose.scale = lerp(pose.scale, job.bindScales.Load(node), weight);
        pose.translation.w = 0.0f;
        poses[job.nodePoseOffset + node] = pose;
    }
}

// ─────────────────────────────────────────────────────────────────────────────

[shader("compute")]
[numthreads(64, 1, 1)]
void main(uint3 dtid : SV_DispatchThreadID)
{
    uint jobIdx = dtid.x;
    if (jobIdx >= pc.jobCount)
        return;

    AnimatorSampleJob job = pc.animatorJobs.Load(jobIdx);

    if (job.animClipIndex >= job.clipCount)
        return;

    if (job.clips.addr == 0 || job.channels.addr == 0 || job.times.addr == 0 || job.values.addr == 0 || pc.sampledPoses.addr == 0)
        return;

    SampledNodePose* poses = pc.sampledPoses.Ptr();
    AnimationBlendEntry playing = (AnimationBlendEntry)0;
    playing.clipIndex = job.animClipIndex;
    playing.time = job.animTime;
    playing.weight = 1.0f;
    SampleClip(job, playing, poses);
    for (uint i = 0u; i < job.blendCount; ++i)
    {
        AnimationBlendEntry blend = job.blends.Load(i);
        if (blend.weight > 0.0f && blend.clipIndex < job.clipCount)
            SampleClip(job, blend, poses);
    }
}
#endif
