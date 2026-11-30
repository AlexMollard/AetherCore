using System;
using System.Collections.Generic;
using System.Text;
using System.Text.Json;

public enum VillagePacket { DiscardEarlyState, Welcome, State, JoinRejected, CommandRejected }

public sealed class VillageNotice
{
	private string message="";
	private float remaining;
	public void Show(string value) { message=value; remaining=4; }
	public void Tick(float deltaTime) { remaining=MathF.Max(0,remaining-deltaTime); }
	public void Clear() { message=""; remaining=0; }
	public string TextFor(string fallback) => remaining > 0 ? message : fallback;
}

// Reflection-free validation shared by the native and trimmed browser client.
public static class VillageProtocol
{
	private static readonly UTF8Encoding Utf8 = new(false,true);

	public static VillagePacket Classify(JsonElement root,int localPlayer,bool joining)
	{
		try
		{
			// ENet channels are independently ordered: a state can precede reliable welcome.
			// Receive has already bounded bytes/depth/work; discard instead of buffering it.
			if (localPlayer == 0 && joining && Int(root,"v") == 1 && Text(root,"type",32) == "state") return VillagePacket.DiscardEarlyState;
			return Validate(root,localPlayer) switch
			{
				"welcome" => VillagePacket.Welcome,
				"state" => VillagePacket.State,
				"error" => localPlayer > 0 ? VillagePacket.CommandRejected : VillagePacket.JoinRejected,
				_ => throw new JsonException("Unknown server packet type.")
			};
		}
		catch (Exception e) when (e is InvalidOperationException or KeyNotFoundException or FormatException or OverflowException)
		{
			throw new JsonException("Malformed server packet.",e);
		}
	}

	public static bool TryNickname(string input,out string name,out string error)
	{
		name=input.Trim(); error="";
		if (name.Length == 0) name="Traveller";
		try
		{
			if (Utf8.GetByteCount(name) > 32) error="Nickname must fit in 32 UTF-8 bytes. Please use a shorter name.";
			foreach (char character in name) if (char.IsControl(character)) error="Nickname cannot contain control characters.";
		}
		catch (EncoderFallbackException) { error="Nickname contains an incomplete Unicode character. Please re-enter it."; }
		return error.Length == 0;
	}

	public static string Validate(JsonElement root,int localPlayer)
	{
		try { return ValidatePacket(root,localPlayer); }
		catch (Exception e) when (e is InvalidOperationException or KeyNotFoundException or FormatException or OverflowException)
		{
			throw new JsonException("Malformed server packet.",e);
		}
	}

	private static string ValidatePacket(JsonElement root,int localPlayer)
	{
		if (Int(root,"v") != 1) throw new JsonException("Unsupported protocol.");
		string type=Text(root,"type",32);
		if (type == "welcome")
		{
			if (localPlayer > 0) throw new JsonException("Unexpected duplicate welcome.");
			Positive(root,"player"); Text(root,"resume",256,true); Nonnegative(root,"tick"); Positive(root,"rate");
			return type;
		}
		if (type == "error") { Text(root,"message",2048); return type; }
		if (type != "state") throw new JsonException("Unknown server packet type.");
		if (localPlayer <= 0 || Int(root,"you") != localPlayer) throw new JsonException("Snapshot identity mismatch.");
		Nonnegative(root,"tick");
		HashSet<int> players=new();
		JsonElement array=Array(root,"players",256);
		foreach (JsonElement player in array.EnumerateArray())
		{
			int id=Positive(player,"id");
			if (!players.Add(id)) throw new JsonException("Duplicate player ID.");
			Text(player,"name",128,true); Coordinates(player); Health(player); Text(player,"action",64);
			if (id == localPlayer)
			{
				Nonnegative(player,"xp"); HashSet<string> items=new();
				foreach (JsonElement item in Array(player,"inventory",32).EnumerateArray())
				{
					string name=Text(item,"item",32,true); Nonnegative(item,"count");
					if (!items.Add(name) || name is not ("log" or "ore" or "coin")) throw new JsonException("Invalid inventory item.");
				}
			}
			else if (player.TryGetProperty("inventory",out _) || player.TryGetProperty("xp",out _)) throw new JsonException("Unexpected private player progression.");
		}
		if (!players.Contains(localPlayer)) throw new JsonException("Snapshot is missing the local player.");
		HashSet<int> resources=new();
		foreach (JsonElement resource in Array(root,"resources",256).EnumerateArray())
		{
			if (!resources.Add(Positive(resource,"id"))) throw new JsonException("Duplicate resource ID.");
			resource.GetProperty("available").GetBoolean(); Nonnegative(resource,"remaining");
		}
		HashSet<int> enemies=new();
		foreach (JsonElement enemy in Array(root,"enemies",256).EnumerateArray())
		{
			if (!enemies.Add(Positive(enemy,"id"))) throw new JsonException("Duplicate enemy ID.");
			Coordinates(enemy); Health(enemy); enemy.GetProperty("alive").GetBoolean();
		}
		Text(root,"message",2048); root.GetProperty("questComplete").GetBoolean();
		return type;
	}
	private static JsonElement Array(JsonElement e,string key,int maximum)
	{
		JsonElement value=e.GetProperty(key);
		if (value.GetArrayLength() > maximum) throw new JsonException("Snapshot array exceeds limit.");
		return value;
	}
	private static int Int(JsonElement e,string key) => e.GetProperty(key).GetInt32();
	private static int Positive(JsonElement e,string key)
	{
		int value=Int(e,key); if (value <= 0) throw new JsonException("Expected positive "+key+"."); return value;
	}
	private static int Nonnegative(JsonElement e,string key)
	{
		int value=Int(e,key); if (value < 0) throw new JsonException("Expected nonnegative "+key+"."); return value;
	}
	private static string Text(JsonElement e,string key,int maximum,bool required=false)
	{
		string? value=e.GetProperty(key).GetString();
		if (value == null || value.Length > maximum || (required && value.Length == 0)) throw new JsonException("Invalid "+key+".");
		return value;
	}
	private static void Coordinates(JsonElement e)
	{
		if (!float.IsFinite(e.GetProperty("x").GetSingle()) || !float.IsFinite(e.GetProperty("z").GetSingle())) throw new JsonException("Nonfinite coordinate.");
	}
	private static void Health(JsonElement e)
	{
		int hp=Nonnegative(e,"hp"), max=Positive(e,"maxHp");
		if (hp > max) throw new JsonException("Health exceeds maximum.");
	}
}
