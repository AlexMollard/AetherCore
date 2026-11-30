using System;
using System.Collections.Generic;
using System.Globalization;
using System.Numerics;
using System.Text.Json;
using AetherCore;

public sealed class WillowmereClient : EntityScript
{
	public string Host = "127.0.0.1";
	public int Port = 27050;
	public int Ticks, PlayerId, PlayerCount, ServerTick, Health, MaxHealth, Experience, Logs, Ore, Coins;
	public bool Connected, QuestComplete;
	public int HudWidth=1280,HudHeight=720;
	public bool CompactHud;
	public Vector2 ReconnectPoint, DisconnectPoint;
	public string Status = "Preparing the village...", CurrentAction = "", LastMessage = "", Feedback = "";

	private sealed class Actor
	{
		public Entity Entity;
		public WorldLabel Label = null!;
		public Vector3 Target;
		public string Name = "";
		public int Hp, MaxHp;
	}
	private sealed class Resource
	{
		public int Id;
		public string Kind = "";
		public Vector3 Position;
		public Entity Entity;
		public WorldLabel Label = null!;
		public bool Available;
		public int Remaining;
	}

	private ServerConnection? connection;
	private readonly Dictionary<int, Actor> actors = new();
	private readonly List<Resource> resources = new();
	private Entity canvas, camera, marker, statusText, healthText, inventoryText, questText, messageText, hoverText;
	private Entity reconnectButton, disconnectButton, stopButton, nameBox;
	private Entity topPanel, statsPanel, bottomPanel;
	private Entity titleText, subtitleText, journalText;
	private Entity previousCamera;
	private bool previousCursorLock, previousCursorVisible;
	private Actor guide = null!, slime = null!;
	private int guideId, slimeId, sequence;
	private bool helloSent, joining, slimeAlive, worldReady;
	private string credential = "", saveWarning = "";
	private string pendingName = "Traveller";
	private readonly VillageNotice commandNotice = new();
	private float connectAge, snapshotAge, markerLife;
	private Vector2 minBounds, maxBounds;
	private string hoverCommand = "", hoverName = "";
	private int hoverTarget;
	private static readonly Vector4 Ink = new(.09f,.16f,.16f,.96f);
	private static readonly Vector4 Cream = new(.97f,.90f,.73f,1);
	private static readonly Vector4 Gold = new(.94f,.68f,.31f,1);

	public override void OnAttach()
	{
		previousCamera=Camera.Main;
		previousCursorLock=Input.CursorLockRequested;
		previousCursorVisible=Input.OsCursorVisible;
		Input.CursorLockRequested = false;
		Input.OsCursorVisible = true;
		BuildHud();
		camera = Camera.CreateFree(new Vector3(20.19f,37.16f,29.4f), 45);
		Camera.SetYawPitch(camera,35,-48);
		Camera.SetMain(camera);
		Camera.SetOrthographic(camera, 36);
		try
		{
			ReadWorld();
			worldReady = true;
		}
		catch (Exception e)
		{
			Status = "Village setup failed: " + e.Message;
			Log.Error(Status);
			return;
		}
		try
		{
			if (SaveData.TryRead("willowmere_resume", out string saved) && saved.Length <= 256) credential = saved;
		}
		catch (Exception)
		{
			saveWarning = "This device could not read its saved profile. Reconnect credentials remain server-owned.";
		}
		marker = Scene.Instantiate("ClickMarker");
		marker.SetActive(false);
		Join();
	}

	private void ReadWorld()
	{
		string text = Assets.ReadText("project://assets/world/world.json") ?? throw new InvalidOperationException("Missing shared world data.");
		using JsonDocument document = JsonDocument.Parse(text);
		JsonElement root = document.RootElement;
		JsonElement bounds = root.GetProperty("bounds");
		minBounds = new(Number(bounds,"minX"),Number(bounds,"minZ"));
		maxBounds = new(Number(bounds,"maxX"),Number(bounds,"maxZ"));
		foreach (JsonElement r in root.GetProperty("resources").EnumerateArray())
		{
			Resource resource = new() { Id = Integer(r,"id"), Kind = Text(r,"kind"), Position = Position(r) };
			resource.Entity = Scene.Instantiate(resource.Kind == "tree" ? "WillowTree" : "CopperRock", resource.Position);
			resource.Label = Label(16);
			resources.Add(resource);
		}
		JsonElement g = root.GetProperty("guide");
		guideId = Integer(g,"id");
		guide = Spawn("Guide",Position(g),Text(g,"name"));
		JsonElement s = root.GetProperty("slime");
		slimeId = Integer(s,"id");
		slime = Spawn("MeadowSlime",Position(s),Text(s,"name"));
		slime.Entity.SetActive(false);
		LastMessage = "Welcome to Willowmere. Meet Guide Elowen beside the fountain.";
	}

	private void Join()
	{
		if (!worldReady) return;
		if (!VillageProtocol.TryNickname(Ui.GetTextBoxText(nameBox),out pendingName,out string error))
		{
			Status=error;
			return;
		}
		connection?.Dispose();
		connection = new ServerConnection();
		ClearPlayers();
		Connected = false;
		helloSent = false;
		sequence = 0;
		commandNotice.Clear();
		connectAge = snapshotAge = 0;
		joining = connection.Connect(Host, Port, targetAlias: "willowmere");
		Status = joining ? "Joining Willowmere..." : "Join failed: " + connection.LastError;
		Ui.ClearFocus();
	}

	private void Leave(string reason)
	{
		connection?.Disconnect();
		joining = Connected = helloSent = false;
		Status = reason;
		commandNotice.Clear();
		ClearPlayers();
		slimeAlive = false;
		if (slime != null) slime.Entity.SetActive(false);
		foreach (Resource r in resources) r.Available = false;
		marker.SetActive(false);
		Ui.ClearFocus();
	}

	public override void OnUpdate(float deltaTime)
	{
		Ticks++;
		commandNotice.Tick(deltaTime);
		Vector4 canvasRect=Ui.GetRect(canvas);
		if (canvasRect.Z > 0 && canvasRect.W > 0 && ((int)canvasRect.Z != HudWidth || (int)canvasRect.W != HudHeight)) LayoutHud((int)canvasRect.Z,(int)canvasRect.W);
		Camera.SetPosition(camera,new Vector3(20.19f,37.16f,29.4f));
		Camera.SetYawPitch(camera,35,-48);
		if (Ui.WasActivated(reconnectButton)) Join();
		if (Ui.WasActivated(disconnectButton)) Leave("Disconnected. Your server profile is saved; Reconnect to return.");
		if (Ui.WasActivated(stopButton) && Connected) SendCommand("stop");
		PollNetwork(deltaTime);
		foreach (Actor a in actors.Values)
		{
			Vector3 old = a.Entity.Position;
			Vector3 next = Vector3.Lerp(old, a.Target, Math.Clamp(deltaTime * 16,0,1));
			a.Entity.Position = next;
			Vector3 direction = next-old;
			if (direction.LengthSquared() > .00001f) a.Entity.EulerDegrees = new(0,MathF.Atan2(direction.X,direction.Z)*180/MathF.PI,0);
			a.Label.Track(next+new Vector3(0,2.6f,0), a.Name + (a.Hp < a.MaxHp ? $"  {a.Hp}/{a.MaxHp}" : ""));
		}
		if (guide != null) guide.Label.Track(guide.Target+new Vector3(0,2.8f,0),"Guide Elowen  /  TALK");
		if (slime != null && slimeAlive) slime.Label.Track(slime.Target+new Vector3(0,1.7f,0),$"Meadow Slime  {slime.Hp}/{slime.MaxHp}");
		foreach (Resource r in resources)
		{
			r.Label.Track(r.Position+new Vector3(0,r.Kind == "tree" ? 4.6f : 1.6f,0),
				Connected ? (r.Available ? (r.Kind == "tree" ? "Willow / CHOP" : "Copper / MINE") + $"  {r.Remaining}" : "Regrowing...") : "");
		}
		Pick();
		if (Connected && Input.IsMousePressed(MouseButton.Left) && !PointerOnHud())
		{
			Ui.ClearFocus();
			if (hoverCommand.Length > 0) SendCommand(hoverCommand,hoverTarget);
			else if (TryGround(Input.MousePosition,out Vector2 ground) && ground.X >= minBounds.X && ground.Y >= minBounds.Y && ground.X < maxBounds.X && ground.Y < maxBounds.Y)
			{
				SendCommand("move",0,ground);
				marker.Position = new(ground.X,.08f,ground.Y);
				marker.SetActive(true);
				markerLife = 1.2f;
			}
		}
		if (markerLife > 0 && (markerLife -= deltaTime) <= 0) marker.SetActive(false);
		UpdateHud();
	}

	private void PollNetwork(float deltaTime)
	{
		if (connection == null || (!joining && !Connected)) return;
		connection.Poll();
		connectAge += deltaTime;
		if (connection.IsConnected && !helloSent)
		{
			helloSent = connection.Send("{\"v\":1,\"type\":\"hello\",\"name\":"+Quote(pendingName)+",\"resume\":"+Quote(credential)+"}");
			if (!helloSent) { Leave("Could not send greeting: " + connection.LastError); return; }
		}
		for (int i=0; i<16 && connection.TryReceive(out string packet); i++)
		{
			try { Receive(packet); }
			catch (Exception e) when (e is JsonException or InvalidOperationException or FormatException or KeyNotFoundException or OverflowException)
			{
				Leave("Server sent an invalid message: " + e.Message);
				return;
			}
		}
		if (Connected)
		{
			snapshotAge += deltaTime;
			if (!connection.IsConnected || snapshotAge > 12) Leave("Connection lost. Reconnect to resume your server profile.");
		}
		else if (joining && connectAge > 15) Leave("Join timed out. Check that the Willowmere server and browser gateway are running.");
	}

	private void Receive(string packet)
	{
		if (packet.Length > 65536) throw new JsonException("Message too large.");
		using JsonDocument document = JsonDocument.Parse(packet, new JsonDocumentOptions { MaxDepth = 12 });
		JsonElement root = document.RootElement;
		VillagePacket disposition = VillageProtocol.Classify(root,Connected ? PlayerId : 0,joining);
		if (disposition == VillagePacket.DiscardEarlyState) return;
		if (disposition == VillagePacket.Welcome)
		{
			PlayerId = Integer(root,"player");
			credential = Text(root,"resume");
			if (credential.Length is 0 or > 256) throw new JsonException("Invalid resume credential.");
			try { SaveData.Write("willowmere_resume",credential); }
			catch (Exception) { saveWarning = "Reconnect credential could not be saved on this device."; }
			Connected = true;
			joining = false;
			snapshotAge = 0;
			Status = "Connected to Willowmere";
			return;
		}
		if (disposition == VillagePacket.JoinRejected) { Leave(Text(root,"message")); return; }
		if (disposition == VillagePacket.CommandRejected)
		{
			commandNotice.Show(Text(root,"message"));
			return;
		}
		int tick = Integer(root,"tick");
		if (tick < ServerTick) return;
		ServerTick = tick;
		if (Integer(root,"you") != PlayerId) throw new JsonException("Snapshot identity mismatch.");
		snapshotAge = 0;
		HashSet<int> live = new();
		JsonElement players = root.GetProperty("players");
		if (players.GetArrayLength() > 256) throw new JsonException("Too many visible players.");
		foreach (JsonElement p in players.EnumerateArray())
		{
			int id = Integer(p,"id");
			Vector3 position = Position(p);
			if (!actors.TryGetValue(id,out Actor? actor))
			{
				actor = Spawn("Traveller",position,Text(p,"name"));
				if (id == PlayerId) actor.Label.SetColor(Gold);
				actors.Add(id,actor);
			}
			live.Add(id);
			actor.Target = position;
			actor.Hp = Integer(p,"hp"); actor.MaxHp = Integer(p,"maxHp");
			if (id == PlayerId)
			{
				Health=actor.Hp; MaxHealth=actor.MaxHp; CurrentAction=Text(p,"action"); Experience=Integer(p,"xp");
				Logs=Ore=Coins=0;
				foreach (JsonElement item in p.GetProperty("inventory").EnumerateArray())
				{
					string kind=Text(item,"item"); int count=Integer(item,"count");
					if (kind == "log") Logs=count; else if (kind == "ore") Ore=count; else if (kind == "coin") Coins=count;
				}
			}
		}
		List<int> removed=new();
		foreach (int id in actors.Keys) if (!live.Contains(id)) removed.Add(id);
		foreach (int id in removed) { actors[id].Label.Destroy(); actors[id].Entity.Destroy(); actors.Remove(id); }
		PlayerCount=actors.Count;
		foreach (JsonElement r in root.GetProperty("resources").EnumerateArray())
		{
			int id=Integer(r,"id");
			foreach (Resource resource in resources) if (resource.Id == id)
			{
				resource.Available=r.GetProperty("available").GetBoolean(); resource.Remaining=Integer(r,"remaining");
				resource.Entity.Scale = resource.Available ? Vector3.One : new Vector3(.45f,.18f,.45f);
			}
		}
		slimeAlive=false;
		foreach (JsonElement enemy in root.GetProperty("enemies").EnumerateArray()) if (Integer(enemy,"id") == slimeId)
		{
			slimeAlive=enemy.GetProperty("alive").GetBoolean();
			slime.Hp=Integer(enemy,"hp"); slime.MaxHp=Integer(enemy,"maxHp"); slime.Target=Position(enemy);
			slime.Entity.Position=slime.Target;
		}
		slime.Entity.SetActive(slimeAlive);
		if (!slimeAlive) slime.Label.Track(new Vector3(0,-1000,0),"");
		LastMessage=Text(root,"message");
		QuestComplete=root.GetProperty("questComplete").GetBoolean();
	}

	private void SendCommand(string type,int target=0,Vector2 ground=default)
	{
		if (!Connected || connection == null) return;
		string extra=type == "move" ? ",\"x\":"+ground.X.ToString("R",CultureInfo.InvariantCulture)+",\"z\":"+ground.Y.ToString("R",CultureInfo.InvariantCulture) : target != 0 ? ",\"target\":"+target : "";
		if (!connection.Send("{\"v\":1,\"type\":"+Quote(type)+",\"seq\":"+(++sequence)+extra+"}")) Leave("Send failed: "+connection.LastError);
	}

	private bool TryGround(Vector2 pointer,out Vector2 ground)
		=> VillageMath.TryGround(pointer,Camera.WorldToScreen(Vector3.Zero),Camera.WorldToScreen(Vector3.UnitX),Camera.WorldToScreen(Vector3.UnitZ),out ground);

	private void Pick()
	{
		hoverCommand=hoverName=""; hoverTarget=0;
		if (!Connected || PointerOnHud()) return;
		float best=42*42;
		void Candidate(Vector3 at,int id,string command,string name,float radius)
		{
			Vector2 screen=Camera.WorldToScreen(at);
			if (screen.X < 0 || screen.Y < 0) return;
			float distance=Vector2.DistanceSquared(Input.MousePosition,screen);
			if (distance <= radius*radius && distance < best) { best=distance;hoverTarget=id;hoverCommand=command;hoverName=name; }
		}
		foreach (Resource r in resources) if (r.Available) Candidate(r.Position+new Vector3(0,r.Kind == "tree" ? 1.5f : .5f,0),r.Id,"gather",r.Kind == "tree" ? "Chop willow  /  logs" : "Mine copper  /  ore",42);
		Candidate(guide.Target+Vector3.UnitY,guideId,"talk","Talk to Guide Elowen",35);
		if (slimeAlive) Candidate(slime.Target+Vector3.UnitY*.5f,slimeId,"attack","Attack Meadow Slime",35);
	}

	private Actor Spawn(string prefab,Vector3 position,string name)
	{
		Entity entity=Scene.Instantiate(prefab,position);
		if (!entity.IsValid) throw new InvalidOperationException("Missing prefab: "+prefab);
		entity.Name=name;
		return new Actor { Entity=entity,Target=position,Name=name,Label=Label(16) };
	}
	private WorldLabel Label(float size)
	{
		WorldLabel label=new(210,25,canvas); label.SetFontSize(size); label.SetColor(Cream); return label;
	}
	private void ClearPlayers()
	{
		foreach (Actor a in actors.Values) { a.Label.Destroy(); a.Entity.Destroy(); }
		actors.Clear(); PlayerCount=0; ServerTick=0;
		Health=MaxHealth=Experience=Logs=Ore=Coins=0;
		QuestComplete=false; CurrentAction="";
	}

	private void BuildHud()
	{
		canvas=Ui.CreateCanvas();
		topPanel=Panel(new(0,0),16,16,350,130);
		titleText=TextElement(new(0,0),32,27,320,32,"WILLOWMERE",27,Gold);
		subtitleText=TextElement(new(0,0),32,62,310,24,"A little village. A shared adventure.",16,Cream);
		statusText=TextElement(new(0,0),32,94,310,42,Status,15,Cream);
		statsPanel=Panel(new(1,0),-276,16,260,292);
		journalText=TextElement(new(1,0),-258,30,224,25,"TRAVELLER'S JOURNAL",18,Gold);
		healthText=TextElement(new(1,0),-258,66,224,62,"Waiting for server...",16,Cream);
		inventoryText=TextElement(new(1,0),-258,137,224,64,"SATCHEL\nLogs  --    Ore  --",17,Cream);
		questText=TextElement(new(1,0),-258,213,224,82,"FIRST STEPS\nMeet Guide Elowen.",15,Gold);
		bottomPanel=Panel(new(0,1),16,-146,710,130);
		messageText=TextElement(new(0,1),32,-133,675,45,"",16,Cream);
		hoverText=TextElement(new(0,1),32,-85,675,22,"Click the ground to walk. Trees: logs. Rocks: ore. Slime: combat.",15,Gold);
		nameBox=Ui.CreateTextBox(canvas); Place(nameBox,new(0,1),32,-52,180,29);Ui.SetTextBoxText(nameBox,"Traveller");Ui.SetMaxLength(nameBox,32);Ui.SetFontSize(nameBox,15);
		reconnectButton=Button("Reconnect",new(0,1),224,-52,138,29);
		disconnectButton=Button("Disconnect",new(0,1),374,-52,138,29);
		stopButton=Button("Stop action",new(0,1),524,-52,184,29);
		LayoutHud(HudWidth,HudHeight);
	}
	private void LayoutHud(int width,int height)
	{
		HudWidth=width; HudHeight=height;
		VillageHudLayout layout=VillageHudLayout.Calculate(width,height);
		CompactHud=layout.Compact;
		void Rect(Entity entity,Vector4 rect) => Place(entity,Vector2.Zero,rect.X,rect.Y,rect.Z,rect.W);
		void Inside(Entity entity,Vector4 panel,float x,float y,float h,float size)
		{
			Rect(entity,new(panel.X+x,panel.Y+y,panel.Z-2*x,h)); Ui.SetFontSize(entity,size);
		}
		Rect(topPanel,layout.Top); Rect(statsPanel,layout.Stats); Rect(bottomPanel,layout.Bottom);
		Inside(titleText,layout.Top,12,CompactHud ? 8 : 10,32,CompactHud ? 20 : 27);
		subtitleText.SetActive(!CompactHud);
		Inside(subtitleText,layout.Top,12,46,24,15);
		Inside(statusText,layout.Top,12,CompactHud ? 37 : 78,42,CompactHud ? 12 : 15);
		Inside(journalText,layout.Stats,12,10,22,CompactHud ? 13 : 16);
		Inside(healthText,layout.Stats,12,CompactHud ? 36 : 44,42,CompactHud ? 12 : 15);
		Inside(inventoryText,layout.Stats,12,CompactHud ? 81 : 99,CompactHud ? 38 : 62,CompactHud ? 12 : 15);
		Inside(questText,layout.Stats,12,CompactHud ? 127 : 168,CompactHud ? 58 : 76,CompactHud ? 11 : 14);
		Inside(messageText,layout.Bottom,12,10,CompactHud ? 36 : 46,CompactHud ? 12 : 14);
		hoverText.SetActive(!CompactHud);
		Inside(hoverText,layout.Bottom,12,58,32,13);
		Rect(nameBox,layout.Name); Rect(reconnectButton,layout.Reconnect); Rect(disconnectButton,layout.Disconnect); Rect(stopButton,layout.Stop);
		foreach (Entity button in new[] { nameBox,reconnectButton,disconnectButton,stopButton }) Ui.SetFontSize(button,CompactHud ? 12 : 14);
		ReconnectPoint=new(layout.Reconnect.X+layout.Reconnect.Z/2,layout.Reconnect.Y+layout.Reconnect.W/2);
		DisconnectPoint=new(layout.Disconnect.X+layout.Disconnect.Z/2,layout.Disconnect.Y+layout.Disconnect.W/2);
	}
	private Entity Button(string label,Vector2 anchor,float x,float y,float w,float h)
	{
		Entity e=Ui.CreateButton(canvas);Place(e,anchor,x,y,w,h);Ui.SetButtonLabel(e,label);Ui.SetFontSize(e,15);return e;
	}
	private Entity Panel(Vector2 anchor,float x,float y,float w,float h)
	{
		Entity e=Ui.CreateImage(canvas);Place(e,anchor,x,y,w,h);Ui.SetImageColor(e,Ink);Ui.SetImageCornerRadius(e,12);return e;
	}
	private Entity TextElement(Vector2 anchor,float x,float y,float w,float h,string text,float size,Vector4 color)
	{
		Entity e=Ui.CreateText(canvas,text);Place(e,anchor,x,y,w,h);Ui.SetFontSize(e,size);Ui.SetTextColor(e,color);Ui.SetTextAlign(e,UiHAlign.Left,UiVAlign.Top);return e;
	}
	private static void Place(Entity e,Vector2 anchor,float x,float y,float w,float h)
	{
		Ui.SetAnchors(e,anchor,anchor);Ui.SetPivot(e,Vector2.Zero);Ui.SetRect(e,x,y,w,h);
	}
	private bool PointerOnHud() => Ui.Contains(topPanel,Input.MousePosition) || Ui.Contains(statsPanel,Input.MousePosition) || Ui.Contains(bottomPanel,Input.MousePosition);
	private void UpdateHud()
	{
		Ui.SetText(statusText,Status+(Connected ? $"\n{PlayerCount} traveller(s) nearby" : ""));
		Ui.SetText(healthText,Connected ? $"{(CompactHud ? "HP" : "HEALTH")}  {Health} / {MaxHealth}\n{CurrentAction.ToUpperInvariant()}  /  XP {Experience}" : "Server world\nReconnect to begin.");
		Ui.SetText(inventoryText,Connected ? (CompactHud ? $"Logs {Logs}  Ore {Ore}\nCoins {Coins}" : $"SATCHEL\nLogs  {Logs}    Ore  {Ore}\nCoins  {Coins}") : "Join to see inventory.");
		Ui.SetText(questText,QuestComplete ? (CompactHud ? "QUEST COMPLETE\nElowen thanks you!" : "FIRST STEPS / COMPLETE\nElowen thanks you!\nExplore the meadow.") : (CompactHud ? "Elowen: 5 logs = 5 coins\nClick her to deliver." : "FIRST STEPS\nElowen: 5 logs for 5 coins.\nClick her to deliver."));
		Feedback=commandNotice.TextFor(saveWarning.Length > 0 ? saveWarning : LastMessage);
		Ui.SetText(messageText,Feedback);
		Ui.SetText(hoverText,hoverName.Length > 0 ? hoverName+"  /  LEFT CLICK" : "Ground: walk / Willow: chop / Copper: mine\nGuide: talk / Slime: attack");
	}
	private static int Integer(JsonElement e,string name) => e.GetProperty(name).GetInt32();
	private static string Text(JsonElement e,string name) => e.GetProperty(name).GetString() ?? "";
	private static float Number(JsonElement e,string name)
	{
		float value=e.GetProperty(name).GetSingle();
		if (!float.IsFinite(value)) throw new JsonException("Nonfinite coordinate.");
		return value;
	}
	private static Vector3 Position(JsonElement e) => new(Number(e,"x"),0,Number(e,"z"));
	private static string Quote(string value) => "\""+JsonEncodedText.Encode(value).ToString()+"\"";

	public override void OnDetach()
	{
		connection?.Dispose(); connection=null;
		ClearPlayers();
		foreach (Resource r in resources) { r.Label.Destroy(); DestroyOwned(r.Entity); }
		resources.Clear();
		if (guide != null) { guide.Label.Destroy(); DestroyOwned(guide.Entity); guide=null!; }
		if (slime != null) { slime.Label.Destroy(); DestroyOwned(slime.Entity); slime=null!; }
		DestroyOwned(marker); marker=default;
		// Canvas destruction includes its UI hierarchy; labels are also safe to destroy explicitly.
		DestroyOwned(canvas); canvas=default;
		if (World.IsValid(previousCamera)) Camera.SetMain(previousCamera);
		DestroyOwned(camera); camera=default;
		Input.CursorLockRequested=previousCursorLock;
		Input.OsCursorVisible=previousCursorVisible;
		Connected=joining=worldReady=false;
	}
	private static void DestroyOwned(Entity entity)
	{
		if (World.IsValid(entity)) entity.Destroy();
	}
}
