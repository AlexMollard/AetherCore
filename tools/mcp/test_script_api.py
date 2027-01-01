"""The C# API outline: what scripts can use, and nothing they cannot."""

from pathlib import Path
import unittest

import script_api

SDK = Path(__file__).resolve().parents[2] / 'managed/AetherCore'
SOURCE = '''
namespace AetherCore;

/// <summary>Moves a <see cref="Entity"/>. Second sentence.</summary>
public static class Mover
{
    private static int s_hidden;

    /// <summary>Speed in units.</summary>
    public static float Speed
    {
        get => 1;
        set { s_hidden = (int)value; }
    }

    public static bool Busy { get; private set; }

    [Obsolete]
    public static void Move(Entity entity,
        float distance = 1f)
    {
        if (distance > 0) { s_hidden++; }
    }

    public enum Mode
    {
        /// <summary>Steps.</summary>
        Walk = 0,
        Run,
    }
}

internal static class Secret
{
    public static void Leak() { }
}
'''


class ScriptApiTests(unittest.TestCase):
    def test_outline_keeps_signatures_and_drops_bodies_and_internals(self):
        types = script_api.parse(SOURCE)
        self.assertEqual(list(types), ['Mover', 'Mover.Mode'])
        self.assertEqual(types['Mover']['summary'], 'Moves a Entity. Second sentence.')
        self.assertEqual(types['Mover']['members'], [
            'public static float Speed { get; set; }  // Speed in units.',
            'public static bool Busy { get; }',
            'public static void Move(Entity entity, float distance = 1f)',
        ])
        self.assertEqual(types['Mover.Mode']['members'], ['Walk = 0  // Steps.', 'Run'])

    def test_the_real_sdk_answers_the_three_kinds_of_question(self):
        self.assertTrue({'EntityScript', 'Physics2D', 'Input', 'Entity'} <= set(script_api.lookup(SDK)['result']['types']))
        script = script_api.lookup(SDK, 'entityscript')['result']
        self.assertTrue(any('void OnUpdate(float deltaTime)' in member for member in script['members']))
        found = script_api.lookup(SDK, 'Physics2D.AddImpulse')['result']['matches']
        self.assertIn('AddImpulse(Entity entity, Vector2 impulse)', found[0])
        self.assertIn('error', script_api.lookup(SDK, 'no such thing anywhere'))

    def test_a_type_is_found_by_its_name_before_types_that_mention_the_word(self):
        self.assertIn('class SaveData', script_api.lookup(SDK, 'save')['result']['matches'][0])

    def test_a_missing_member_is_answered_with_the_closest_real_ones(self):
        errors = ("A.cs(1,2): error CS0117: 'SaveData' does not contain a definition for 'Read'\n"
                  "A.cs(2,2): error CS0117: 'Physics2D' does not contain a definition for 'SetVelocity'\n"
                  "A.cs(3,2): error CS1061: 'MyOwnType' does not contain a definition for 'Foo'")
        hints = script_api.hints(SDK, errors)
        self.assertEqual(set(hints), {'SaveData.Read', 'Physics2D.SetVelocity'})
        self.assertIn('TryRead(', hints['SaveData.Read'][0])
        self.assertTrue(any('SetLinearVelocity(' in member for member in hints['Physics2D.SetVelocity']))
        self.assertEqual(script_api.hints(SDK, 'some other failure'), {})

    def test_a_long_type_keeps_every_member_and_shortens_the_comments(self):
        full, short = script_api._load(SDK)['Ui']['members'], script_api.lookup(SDK, 'Ui')['result']
        self.assertIn('Ui {member}', short['note'])
        self.assertEqual([member.split('  // ')[0] for member in short['members']], [member.split('  // ')[0] for member in full])
        self.assertLess(sum(map(len, short['members'])), 0.7 * sum(map(len, full)))
        self.assertNotIn('note', script_api.lookup(SDK, 'Entity')['result'])


if __name__ == '__main__':
    unittest.main()
