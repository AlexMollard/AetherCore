using System.Numerics;
using System.Text.Json;

static void Check(bool ok, string what) { if (!ok) throw new Exception(what); }
// An oblique orthographic ground projection, including a translated viewport.
var origin = new Vector2(414, 280);
var x = origin + new Vector2(11, 7);
var z = origin + new Vector2(-11, 7);
Check(VillageMath.TryGround(origin + new Vector2(-44, 42), origin, x, z, out var hit), "ground hit");
Check(Vector2.Distance(hit, new Vector2(1, 5)) < 0.0001f, "inverse camera projection");
Check(!VillageMath.TryGround(origin, origin, origin, z, out _), "singular view rejected");
Check(!VillageMath.TryGround(new(float.NaN, 0), origin, x, z, out _), "nonfinite pointer rejected");
Check(VillageMath.HitCircle(new(10,10), new(13,14), 5), "inclusive target edge");
Check(!VillageMath.HitCircle(new(10,10), new(13,14), 4.9f), "outside target");
Console.WriteLine("6 Willowmere client picking assertions passed.");

const string player = "{\"id\":1000,\"name\":\"Oak\",\"x\":1,\"z\":2,\"hp\":100,\"maxHp\":100,\"action\":\"idle\",\"xp\":0,\"inventory\":[{\"item\":\"log\",\"count\":2}]}";
string State(string players) => "{\"v\":1,\"type\":\"state\",\"tick\":7,\"you\":1000,\"players\":["+players+"],\"resources\":[{\"id\":1,\"available\":true,\"remaining\":5}],\"enemies\":[{\"id\":201,\"x\":14.5,\"z\":12.5,\"hp\":30,\"maxHp\":30,\"alive\":true}],\"message\":\"Welcome\",\"questComplete\":false}";
void Valid(string packet) { using var doc = JsonDocument.Parse(packet); VillageProtocol.Validate(doc.RootElement,1000); }
void Reject(string packet,string reason)
{
 try { Valid(packet); throw new Exception("Accepted "+reason); } catch (JsonException) { }
}
Valid(State(player));
Valid(State(player+","+"{\"id\":1001,\"name\":\"Pine\",\"x\":2,\"z\":3,\"hp\":90,\"maxHp\":100,\"action\":\"move\"}"));
Reject(State(""),"missing local player");
Reject(State(player+","+player),"duplicate player IDs");
Reject(State(player).Replace("\"you\":1000","\"you\":999"),"wrong identity");
Reject(State(player).Replace("\"count\":2","\"count\":-2"),"invalid private inventory");
Reject(State(player).Replace("\"remaining\":5","\"remaining\":\"oops\""),"malformed later resource");
Reject(State(player).Replace("\"maxHp\":30","\"maxHp\":-1"),"malformed later enemy");
Reject(State(player).Replace("\"type\":\"state\"","\"type\":\"surprise\""),"unknown packet type");
Check(VillageProtocol.TryNickname(new string('\u00e9',16),out _,out _),"32 UTF8 byte nickname allowed");
Check(VillageProtocol.TryNickname(new string('a',32),out _,out _),"32 ASCII byte nickname allowed");
Check(!VillageProtocol.TryNickname(new string('\u00e9',17),out _,out _),"34 UTF8 byte nickname rejected");
Check(VillageProtocol.TryNickname("\ud83c\udf33Oak",out var unicode,out _) && unicode == "\ud83c\udf33Oak","Unicode name preserved whole");
Check(!VillageProtocol.TryNickname("Oak\ud83c",out _,out _),"unpaired surrogate rejected");
Check(!VillageProtocol.TryNickname("Oak\nPine",out _,out _),"control character rejected");
Console.WriteLine("15 Willowmere protocol/nickname assertions passed.");

VillagePacket Classify(string packet,int identity,bool joining)
{
 using var doc=JsonDocument.Parse(packet);
 return VillageProtocol.Classify(doc.RootElement,identity,joining);
}
Check(Classify(State(player),0,true) == VillagePacket.DiscardEarlyState,"unreliable snapshot before reliable welcome is discarded");
Check(Classify(State(player),1000,false) == VillagePacket.State,"same snapshot applies after welcome");
const string rejected="{\"v\":1,\"type\":\"error\",\"message\":\"Destination blocked.\"}";
Check(Classify(rejected,0,true) == VillagePacket.JoinRejected,"join error is fatal before welcome");
Check(Classify(rejected,1000,false) == VillagePacket.CommandRejected,"blocked destination preserves established connection");
try { Classify(State(""),1000,false); throw new Exception("Accepted missing player after handshake"); } catch (JsonException) { }
try { Classify("{\"v\":2,\"type\":\"state\"}",0,true); throw new Exception("Ignored incompatible early state"); } catch (JsonException) { }
var notice=new VillageNotice();
notice.Show("Destination blocked.");
Check(notice.TextFor("Idle snapshot message") == "Destination blocked.","snapshot does not immediately hide rejection");
notice.Tick(3.9f);
Check(notice.TextFor("Later snapshot") == "Destination blocked.","rejection remains readable for four seconds");
notice.Tick(.2f);
Check(notice.TextFor("Later snapshot") == "Later snapshot","normal server dialogue returns after notice expires");
Console.WriteLine("9 Willowmere handshake/command-feedback assertions passed.");

int layoutAssertions=0;
foreach (var size in new[] { new Vector2(1136,639), new Vector2(900,506), new Vector2(640,360), new Vector2(1920,1080) })
{
 var layout=VillageHudLayout.Calculate(size.X,size.Y);
 bool Contains(Vector4 r,Vector2 p) => p.X >= r.X && p.X <= r.X+r.Z && p.Y >= r.Y && p.Y <= r.Y+r.W;
 var combatPoint=new Vector2(size.X*.58f,size.Y*.83f);
 foreach (var rect in new[] { layout.Top,layout.Stats,layout.Bottom,layout.Name,layout.Reconnect,layout.Disconnect,layout.Stop })
 {
  Check(rect.X >= 0 && rect.Y >= 0 && rect.X+rect.Z <= size.X && rect.Y+rect.W <= size.Y,"HUD fits "+size); layoutAssertions++;
 }
 Check(!Contains(layout.Bottom,combatPoint) && !Contains(layout.Stats,combatPoint) && !Contains(layout.Top,combatPoint),"combat target stays clickable "+size);layoutAssertions++;
 Check(layout.Bottom.X+layout.Bottom.Z < size.X*.5f,"HUD leaves lower-right world clear "+size);layoutAssertions++;
 Check(Contains(layout.Bottom,new(layout.Disconnect.X,layout.Disconnect.Y)) && Contains(layout.Bottom,new(layout.Stop.X+layout.Stop.Z,layout.Stop.Y+layout.Stop.W)),"buttons stay within panel "+size);layoutAssertions++;
}
Console.WriteLine($"{layoutAssertions} Willowmere responsive layout assertions passed.");
