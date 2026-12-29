using System;
using System.Collections.Generic;
using System.Numerics;
using AetherCore;

namespace AetherGame;

/// <summary>The live scene behind the menus: props from the spawn catalogue drop into a pile
/// while the camera drifts slowly around it.</summary>
public sealed class MenuBackdrop : EntityScript
{
    public float DropInterval = 0.55f;
    public int MaxProps = 34;

    private static readonly Vector3 PileCentre = new(0.0f, 0.0f, 0.0f);
    private readonly Queue<Entity> _props = new();
    private float _untilDrop;
    private float _age;

    public override void OnUpdate(float deltaTime)
    {
        _age += deltaTime;
        _untilDrop -= deltaTime;
        if (_untilDrop <= 0.0f)
        {
            _untilDrop = DropInterval;
            Drop();
        }

        // Look left of the pile, so it sits on the right of the screen, clear of the menu.
        float angle = 0.35f * MathF.Sin(_age * 0.12f);
        Vector3 eye = PileCentre + new Vector3(MathF.Sin(angle) * 8.0f, 3.1f, MathF.Cos(angle) * 8.0f);
        Vector3 right = new(MathF.Cos(angle), 0.0f, -MathF.Sin(angle));
        Vector3 look = Vector3.Normalize(PileCentre + new Vector3(0.0f, 0.9f, 0.0f) - right * 2.4f - eye);
        float pitch = MathF.Asin(look.Y) * (180.0f / MathF.PI);
        float yaw = MathF.Atan2(-look.X, -look.Z) * (180.0f / MathF.PI);
        Self.SetTransform(eye, new Vector3(pitch, yaw, 0.0f), Vector3.One);
    }

    private void Drop()
    {
        if (_props.Count >= MaxProps && _props.Dequeue() is { } oldest && World.IsValid(oldest))
        {
            oldest.Destroy();
        }
        PropDef def = PropSpawner.Catalog[AetherCore.Random.Range(0, PropSpawner.Catalog.Length)];
        Vector3 position = PileCentre + new Vector3(AetherCore.Random.Range(-1.1f, 1.1f), 6.0f, AetherCore.Random.Range(-1.1f, 1.1f));
        Entity prop = PropSpawner.Create(def, position, AetherCore.Random.InsideUnitSphere * 180.0f);
        Physics.SetLinearVelocity(prop, new Vector3(0.0f, -2.0f, 0.0f));
        _props.Enqueue(prop);
    }
}
