using System.Numerics;
using AetherCore;
using Xunit;

namespace AetherCore.Tests;

/// <summary>
/// Where a world-tracking label puts itself, and when it takes itself off the screen.
/// </summary>
public sealed class WorldLabelTests : SdkTestBase
{
    [Fact]
    public void ReferenceCanvasConvertsPhysicalProjectionAndOffsetAndRefreshesOnScaleChange()
    {
        float scale = 2;
        Entity actualElement = default;
        Engine.Project = _ => new Vector2(400, 200);
        Engine.ScreenToCanvas = (element, point) => { actualElement = element; return point / scale; };
        WorldLabel label = new(width: 100, height: 20, outlineWidth: 2);
        label.Track(Vector3.Zero, "Alice", new Vector2(60, -40));
        Assert.Equal(label.Element, actualElement);
        UiCall placed = Engine.LastCall(label.Element, "SetRect");
        Assert.Equal(new Vector2(230, 80), new Vector2(placed.A, placed.B));
        Assert.Equal(100, placed.C);
        UiCall outline = Engine.LastCall(Engine.UiElements[0], "SetRect");
        Assert.Equal(new Vector2(228, 78), new Vector2(outline.A, outline.B));
        scale = 1.5f;
        label.Track(Vector3.Zero, "Alice", new Vector2(60, -40));
        placed = Engine.LastCall(label.Element, "SetRect");
        Assert.Equal(460 / scale, placed.A);
        Assert.Equal(160 / scale, placed.B);
    }

    // The sentinel Camera.WorldToScreen returns for a point behind the camera. Repeated
    // here on purpose: the label's cull is a comparison against this exact value, and a
    // test that read the constant from the code under test would not notice it drifting.
    private static readonly Vector2 BehindCamera = new(-1.0f, -1.0f);

    [Fact]
    public void ScreenOffsetMovesTextAndEveryOutlineTogetherAndParticipatesInCache()
    {
        Engine.Project = _ => new Vector2(200, 100);
        WorldLabel label = new(width: 100, height: 20, outlineWidth: 2);
        label.Track(Vector3.Zero, "Alice", new Vector2(30, -40));
        Vector2[] expected = [new(228, 58), new(232, 58), new(228, 62), new(232, 62), new(230, 60)];
        for (int i = 0; i < expected.Length; i++)
        {
            UiCall rect = Engine.LastCall(Engine.UiElements[i], "SetRect");
            Assert.Equal(expected[i], new Vector2(rect.A, rect.B));
            Assert.Equal(100, rect.C);
            Assert.Equal(20, rect.D);
        }
        int calls = Engine.UiCalls.Count;
        label.Track(Vector3.Zero, "Alice", new Vector2(30, -40));
        Assert.Equal(calls, Engine.UiCalls.Count);
        label.Track(Vector3.Zero, "Alice", new Vector2(-10, 20));
        Assert.Equal(calls + 5, Engine.UiCalls.Count);
        UiCall moved = Engine.LastCall(label.Element, "SetRect");
        Assert.Equal(new Vector2(190, 120), new Vector2(moved.A, moved.B));
        label.Track(Vector3.Zero, "Alice");
        UiCall original = Engine.LastCall(label.Element, "SetRect");
        Assert.Equal(new Vector2(200, 100), new Vector2(original.A, original.B));
    }

    [Fact]
    public void OffsetCannotMoveBehindCameraSentinelIntoVisibleSpace()
    {
        Engine.Project = _ => new Vector2(200, 100);
        WorldLabel label = new();
        label.Track(Vector3.Zero, "Alice", new Vector2(20, -10));
        Engine.Project = _ => BehindCamera;
        int calls = Engine.UiCalls.Count;
        label.Track(Vector3.Zero, "Alice", new Vector2(500, 500));
        Assert.Equal(calls, Engine.UiCalls.Count);
        foreach (Entity element in Engine.UiElements) Assert.False(Engine.ActiveState[element.Id]);
        Engine.Project = _ => new Vector2(200, 100);
        label.Track(Vector3.Zero, "Alice", new Vector2(20, -10));
        Assert.Equal(calls, Engine.UiCalls.Count);
        foreach (Entity element in Engine.UiElements) Assert.True(Engine.ActiveState[element.Id]);
    }

    [Theory]
    [InlineData(float.NaN, 0)]
    [InlineData(0, float.PositiveInfinity)]
    [InlineData(float.NegativeInfinity, 0)]
    public void InvalidOffsetHidesWithoutSendingInvalidRectAndCanRecover(float x, float y)
    {
        Engine.Project = _ => new Vector2(200, 100);
        WorldLabel label = new();
        label.Track(Vector3.Zero, "Alice");
        int calls = Engine.UiCalls.Count;
        label.Track(Vector3.Zero, "Alice", new Vector2(x, y));
        Assert.Equal(calls, Engine.UiCalls.Count);
        foreach (Entity element in Engine.UiElements) Assert.False(Engine.ActiveState[element.Id]);
        label.Track(Vector3.Zero, "Alice");
        foreach (Entity element in Engine.UiElements) Assert.True(Engine.ActiveState[element.Id]);
    }

    [Fact]
    public void OffsetOverflowAndInvalidProjectionNeverReachUiAndDestroyedOverloadIsInert()
    {
        WorldLabel label = new();
        int calls = Engine.UiCalls.Count;
        Engine.Project = _ => new Vector2(float.MaxValue, 100);
        label.Track(Vector3.Zero, "", Vector2.Zero);
        int projections = Engine.ProjectionCalls;
        label.Track(Vector3.Zero, "Alice", new Vector2(float.MaxValue, 0));
        foreach (Entity element in Engine.UiElements)
        {
            Assert.False(Engine.ActiveState[element.Id]);
            Assert.Single(Engine.CallsOn(element, "SetRect"));
        }
        Assert.Equal(projections + 1, Engine.ProjectionCalls);
        Engine.Project = _ => new Vector2(float.NaN, 100);
        label.Track(Vector3.Zero, "Alice", Vector2.Zero);
        foreach (Entity element in Engine.UiElements) Assert.Single(Engine.CallsOn(element, "SetRect"));
        label.Destroy();
        calls = Engine.UiCalls.Count;
        projections = Engine.ProjectionCalls;
        label.Track(Vector3.Zero, "Bob", new Vector2(20, 30));
        Assert.Equal(calls, Engine.UiCalls.Count);
        Assert.Equal(projections, Engine.ProjectionCalls);
    }

    [Fact]
    public void AnOutlinedLabelCreatesFourBackingCopiesUnderOneText()
    {
        WorldLabel label = new(width: 100.0f, height: 20.0f);

        Assert.Equal(5, Engine.UiElements.Count);
        // The real text is created LAST so it draws over its backing copies.
        Assert.Equal(Engine.UiElements[4], label.Element);
    }

    [Fact]
    public void OutlineZeroCreatesNoExtraElements()
    {
        WorldLabel label = new(outlineWidth: 0.0f);

        Assert.Single(Engine.UiElements);
        Assert.Equal(Engine.UiElements[0], label.Element);
    }

    [Fact]
    public void EveryElementIsAnchoredTopLeftWithACentrePivot()
    {
        // WorldToScreen hands back top-left-origin pixels, and a centre-anchored element
        // would read them as offsets from the middle of the screen.
        WorldLabel label = new(width: 100.0f, height: 20.0f);

        foreach (Entity element in Engine.UiElements)
        {
            UiCall anchors = Assert.Single(Engine.CallsOn(element, "SetAnchors"));
            Assert.Equal(new Vector4(0.0f, 0.0f, 0.0f, 0.0f), new Vector4(anchors.A, anchors.B, anchors.C, anchors.D));

            UiCall pivot = Assert.Single(Engine.CallsOn(element, "SetPivot"));
            Assert.Equal(0.5f, pivot.A);
            Assert.Equal(0.5f, pivot.B);
        }

        Assert.NotEqual(default, label.Element);
    }

    [Fact]
    public void TrackPutsTheTextAtTheProjectedPoint()
    {
        Engine.Project = _ => new Vector2(640.0f, 360.0f);
        WorldLabel label = new(width: 100.0f, height: 20.0f, outlineWidth: 0.0f);

        label.Track(new Vector3(3.0f, 4.0f, 0.0f), "Alice");

        UiCall rect = Engine.LastCall(label.Element, "SetRect");
        Assert.Equal(640.0f, rect.A);
        Assert.Equal(360.0f, rect.B);
        Assert.Equal(100.0f, rect.C);
        Assert.Equal(20.0f, rect.D);
    }

    [Fact]
    public void TrackWritesTheTextOnEveryCopy()
    {
        Engine.Project = _ => new Vector2(10.0f, 20.0f);
        WorldLabel label = new();

        label.Track(Vector3.Zero, "Alice");

        foreach (Entity element in Engine.UiElements)
        {
            UiCall text = Engine.LastCall(element, "SetText");
            Assert.Equal("Alice", text.Text);
        }
    }

    [Fact]
    public void TrackOffsetsTheBackingCopiesDiagonallyByTheOutlineWidth()
    {
        Engine.Project = _ => new Vector2(200.0f, 100.0f);
        WorldLabel label = new(width: 100.0f, height: 20.0f, outlineWidth: 2.0f);

        label.Track(Vector3.Zero, "Alice");

        Vector2[] expected =
        [
            new(198.0f, 98.0f),
            new(202.0f, 98.0f),
            new(198.0f, 102.0f),
            new(202.0f, 102.0f),
        ];
        for (int i = 0; i < expected.Length; i++)
        {
            UiCall rect = Engine.LastCall(Engine.UiElements[i], "SetRect");
            Assert.Equal(expected[i], new Vector2(rect.A, rect.B));
        }

        // ...and the real text sits exactly on the projected point, not offset with them.
        UiCall textRect = Engine.LastCall(label.Element, "SetRect");
        Assert.Equal(new Vector2(200.0f, 100.0f), new Vector2(textRect.A, textRect.B));
    }

    [Fact]
    public void TrackShowsTheLabelWhenThePointIsInFrontOfTheCamera()
    {
        Engine.Project = _ => new Vector2(200.0f, 100.0f);
        WorldLabel label = new();

        label.Track(Vector3.Zero, "Alice");

        foreach (Entity element in Engine.UiElements)
        {
            Assert.True(Engine.ActiveState[element.Id]);
        }
    }

    [Fact]
    public void TrackHidesEveryElementWhenThePointIsBehindTheCamera()
    {
        Engine.Project = _ => BehindCamera;
        WorldLabel label = new();

        label.Track(Vector3.Zero, "Alice");

        foreach (Entity element in Engine.UiElements)
        {
            Assert.False(Engine.ActiveState[element.Id]);
        }

        Assert.NotEqual(default, label.Element);
    }

    [Fact]
    public void TrackDoesNotMoveAHiddenLabelToTheSentinelCorner()
    {
        // The whole point of the cull: (-1, -1) is not a position, and writing it would
        // pin the label to the top-left corner of the screen instead of hiding it.
        Engine.Project = _ => BehindCamera;
        WorldLabel label = new();
        int rectCallsFromConstruction = Engine.UiCalls.FindAll(c => c.Op == "SetRect").Count;

        label.Track(Vector3.Zero, "Alice");

        Assert.Equal(rectCallsFromConstruction, Engine.UiCalls.FindAll(c => c.Op == "SetRect").Count);
    }

    [Fact]
    public void ALabelComesBackWhenThePointReturnsInFrontOfTheCamera()
    {
        WorldLabel label = new(outlineWidth: 0.0f);

        Engine.Project = _ => BehindCamera;
        label.Track(Vector3.Zero, "Alice");
        Assert.False(Engine.ActiveState[label.Element.Id]);

        Engine.Project = _ => new Vector2(50.0f, 60.0f);
        label.Track(Vector3.Zero, "Alice");

        Assert.True(Engine.ActiveState[label.Element.Id]);
        UiCall rect = Engine.LastCall(label.Element, "SetRect");
        Assert.Equal(new Vector2(50.0f, 60.0f), new Vector2(rect.A, rect.B));
    }

    [Fact]
    public void SetFontAndSetFontSizeReachTheOutlineToo()
    {
        // A backing copy laid out differently from the string it sits behind reads as a
        // blur, so these two must never be applied to the text alone.
        WorldLabel label = new();

        label.SetFont("IBMPlexMono-Italic");
        label.SetFontSize(18.0f);

        foreach (Entity element in Engine.UiElements)
        {
            Assert.Equal("IBMPlexMono-Italic", Assert.Single(Engine.CallsOn(element, "SetFont")).Text);
            Assert.Equal(18.0f, Assert.Single(Engine.CallsOn(element, "SetFontSize")).A);
        }

        Assert.NotEqual(default, label.Element);
    }

    [Fact]
    public void SetColorLeavesTheOutlineAlone()
    {
        WorldLabel label = new();
        int outlineColorCalls = Engine.UiCalls.FindAll(c => c.Op == "SetTextColor").Count;

        label.SetColor(new Vector4(1.0f, 0.0f, 0.0f, 1.0f));

        Assert.Equal(outlineColorCalls + 1, Engine.UiCalls.FindAll(c => c.Op == "SetTextColor").Count);
        UiCall applied = Engine.LastCall(label.Element, "SetTextColor");
        Assert.Equal(new Vector4(1.0f, 0.0f, 0.0f, 1.0f), new Vector4(applied.A, applied.B, applied.C, applied.D));
    }

    [Fact]
    public void DestroyTakesEveryElementWithIt()
    {
        WorldLabel label = new();

        label.Destroy();

        Assert.Equal(5, Engine.Destroyed.Count);
        Assert.Equal(default, label.Element);
    }

    [Fact]
    public void DestroyIsSafeTwice()
    {
        WorldLabel label = new();

        label.Destroy();
        label.Destroy();

        Assert.Equal(5, Engine.Destroyed.Count);
    }

    [Fact]
    public void TrackAfterDestroyDoesNothing()
    {
        WorldLabel label = new();
        label.Destroy();
        int callsBefore = Engine.UiCalls.Count;

        label.Track(Vector3.Zero, "Alice");

        Assert.Equal(callsBefore, Engine.UiCalls.Count);
    }
    [Fact]
    public void EmptyLabelsStartHiddenAndDoNotCrossTheBackendAgain()
    {
        WorldLabel label = new();
        foreach (Entity element in Engine.UiElements)
        {
            Assert.False(Engine.ActiveState[element.Id]);
        }
        int uiCalls = Engine.UiCalls.Count, activeCalls = Engine.ActiveCalls;
        for (int i = 0; i < 1000; i++)
        {
            label.Track(new Vector3(i, 2, 3), string.Empty);
        }
        Assert.Equal(0, Engine.ProjectionCalls);
        Assert.Equal(uiCalls, Engine.UiCalls.Count);
        Assert.Equal(activeCalls, Engine.ActiveCalls);
    }

    [Fact]
    public void UnchangedVisibleTextAndPointOnlyReproject()
    {
        Engine.Project = _ => new Vector2(200, 100);
        WorldLabel label = new();
        label.Track(Vector3.Zero, "Alice");
        int uiCalls = Engine.UiCalls.Count, activeCalls = Engine.ActiveCalls;
        for (int i = 0; i < 100; i++)
        {
            label.Track(Vector3.Zero, "Alice");
        }
        Assert.Equal(101, Engine.ProjectionCalls);
        Assert.Equal(uiCalls, Engine.UiCalls.Count);
        Assert.Equal(activeCalls, Engine.ActiveCalls);
        Engine.Project = _ => new Vector2(205, 110);
        label.Track(Vector3.Zero, "Alice");
        Assert.Equal(uiCalls + 5, Engine.UiCalls.Count);
        Assert.Equal(new Vector2(205, 110), new Vector2(Engine.LastCall(label.Element, "SetRect").A, Engine.LastCall(label.Element, "SetRect").B));
    }

    [Fact]
    public void EmptyThenBehindThenVisibleRestoresEveryCopyAndRetainsStyling()
    {
        Engine.Project = _ => new Vector2(200, 100);
        WorldLabel label = new();
        label.Track(Vector3.Zero, "Alice");
        label.Track(Vector3.Zero, string.Empty);
        int uiCalls = Engine.UiCalls.Count, activeCalls = Engine.ActiveCalls, projections = Engine.ProjectionCalls;
        for (int i = 0; i < 100; i++)
        {
            label.Track(Vector3.Zero, string.Empty);
        }
        Assert.Equal(projections, Engine.ProjectionCalls);
        Assert.Equal(uiCalls, Engine.UiCalls.Count);
        Assert.Equal(activeCalls, Engine.ActiveCalls);
        label.SetFont("Roboto");
        label.SetFontSize(18);
        label.SetColor(new Vector4(1, 0, 0, 1));
        Engine.Project = _ => BehindCamera;
        label.Track(Vector3.Zero, "Bob");
        uiCalls = Engine.UiCalls.Count;
        activeCalls = Engine.ActiveCalls;
        label.Track(Vector3.Zero, "Bob");
        Assert.Equal(uiCalls, Engine.UiCalls.Count);
        Assert.Equal(activeCalls, Engine.ActiveCalls);
        Engine.Project = _ => new Vector2(50, 60);
        label.Track(Vector3.Zero, "Bob");
        foreach (Entity element in Engine.UiElements)
        {
            Assert.True(Engine.ActiveState[element.Id]);
            Assert.Equal("Bob", Engine.LastCall(element, "SetText").Text);
            Assert.Equal("Roboto", Engine.LastCall(element, "SetFont").Text);
            Assert.Equal(18, Engine.LastCall(element, "SetFontSize").A);
        }
        Assert.Equal(new Vector2(50, 60), new Vector2(Engine.LastCall(label.Element, "SetRect").A, Engine.LastCall(label.Element, "SetRect").B));
        Assert.Equal(1, Engine.LastCall(label.Element, "SetTextColor").A);
        Assert.Equal(0, Engine.LastCall(label.Element, "SetTextColor").B);
    }

    [Fact]
    public void EveryCachedOperationAndStyleAfterDestroyIsInert()
    {
        WorldLabel label = new();
        label.Track(Vector3.Zero, "Alice");
        label.Destroy();
        int uiCalls = Engine.UiCalls.Count, activeCalls = Engine.ActiveCalls, projections = Engine.ProjectionCalls;
        label.Track(Vector3.Zero, string.Empty);
        label.Track(Vector3.Zero, "Alice");
        label.SetFont("Roboto");
        label.SetFontSize(12);
        label.SetColor(Vector4.One);
        label.Destroy();
        Assert.Equal(uiCalls, Engine.UiCalls.Count);
        Assert.Equal(activeCalls, Engine.ActiveCalls);
        Assert.Equal(projections, Engine.ProjectionCalls);
        Assert.Equal(5, Engine.Destroyed.Count);
    }

}
