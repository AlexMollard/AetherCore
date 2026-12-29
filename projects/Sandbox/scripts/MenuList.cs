using System;
using System.Numerics;
using AetherCore;

namespace AetherGame;

/// <summary>A vertical list of menu choices, shared by the main and pause menus. The highlighted row
/// slides right behind an accent bar, and rows arrive one after another when the list is shown.</summary>
public sealed class MenuList
{
    private const float RowHeight = 58.0f;
    private const float RowGap = 8.0f;
    private const float Stagger = 0.06f;
    private const float EnterSeconds = 0.35f;
    private const float HighlightRate = 14.0f;

    private struct Row
    {
        public Entity Button;
        public Entity Bar;
        public Entity Label;
        public float Highlight;
    }

    private readonly Row[] _rows;
    private readonly Vector2 _origin;
    private readonly float _width;
    private float _age;

    /// <summary><paramref name="origin"/> is the first row's top-left, measured from <paramref name="anchor"/>.</summary>
    public MenuList(Entity canvas, Vector2 anchor, Vector2 origin, float width, params string[] labels)
    {
        _origin = origin;
        _width = width;
        _rows = new Row[labels.Length];
        for (int i = 0; i < labels.Length; ++i)
        {
            Entity button = Ui.CreateImage(canvas);
            Entity bar = Ui.CreateImage(canvas);
            Entity label = Ui.CreateText(canvas, labels[i]);
            foreach (Entity part in new[] { button, bar, label })
            {
                Ui.SetAnchors(part, anchor, anchor);
                Ui.SetPivot(part, Vector2.Zero);
            }
            Ui.SetSelectable(button);
            Ui.SetImageCornerRadius(button, 6.0f);
            Ui.SetImageCornerRadius(bar, 2.0f);
            Ui.SetFontSize(label, 26.0f);
            Ui.SetTextAlign(label, UiHAlign.Left, UiVAlign.Middle);
            _rows[i] = new Row { Button = button, Bar = bar, Label = label };
        }
        Layout();
    }

    public void SetActive(bool active)
    {
        foreach (Row row in _rows)
        {
            row.Button.SetActive(active);
            row.Bar.SetActive(active);
            row.Label.SetActive(active);
        }
        if (active)
        {
            _age = 0.0f;
            Layout();
            Ui.SetFocus(_rows[0].Button);
        }
    }

    /// <summary>Animates the list and returns the row activated this frame, or -1.</summary>
    public int Tick(float deltaTime)
    {
        _age += deltaTime;
        int highlighted = -1;
        int activated = -1;
        for (int i = 0; i < _rows.Length; ++i)
        {
            if (Ui.IsHovered(_rows[i].Button))
            {
                highlighted = i;
            }
            else if (highlighted < 0 && Ui.IsFocused(_rows[i].Button))
            {
                highlighted = i;
            }
            if (Ui.WasActivated(_rows[i].Button))
            {
                activated = i;
            }
        }
        float blend = 1.0f - MathF.Exp(-HighlightRate * deltaTime);
        for (int i = 0; i < _rows.Length; ++i)
        {
            _rows[i].Highlight = Mathf.Lerp(_rows[i].Highlight, i == highlighted ? 1.0f : 0.0f, blend);
        }
        Layout();
        return activated;
    }

    private void Layout()
    {
        for (int i = 0; i < _rows.Length; ++i)
        {
            Row row = _rows[i];
            float remaining = 1.0f - Mathf.Clamp01((_age - i * Stagger) / EnterSeconds);
            float enter = 1.0f - remaining * remaining * remaining;
            float x = _origin.X - 40.0f * (1.0f - enter);
            float y = _origin.Y + i * (RowHeight + RowGap);
            float barHeight = RowHeight * (0.35f + 0.65f * row.Highlight);

            Ui.SetRect(row.Button, x, y, _width, RowHeight);
            Ui.SetImageColor(row.Button, new Vector4(1.0f, 1.0f, 1.0f, enter * (0.03f + 0.09f * row.Highlight)));
            Ui.SetRect(row.Bar, x, y + (RowHeight - barHeight) * 0.5f, 4.0f, barHeight);
            Ui.SetImageColor(row.Bar, UiTheme.Accent with { W = enter * (0.25f + 0.75f * row.Highlight) });
            Ui.SetRect(row.Label, x + 24.0f + 12.0f * row.Highlight, y, _width - 40.0f, RowHeight);
            Ui.SetTextColor(row.Label, Vector4.Lerp(UiTheme.TextMuted, UiTheme.TextColor, row.Highlight) with { W = enter });
        }
    }
}
