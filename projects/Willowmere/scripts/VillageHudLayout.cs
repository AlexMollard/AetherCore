using System;
using System.Numerics;

public readonly record struct VillageHudLayout(bool Compact,Vector4 Top,Vector4 Stats,Vector4 Bottom,Vector4 Name,Vector4 Reconnect,Vector4 Disconnect,Vector4 Stop)
{
	public static VillageHudLayout Calculate(float width,float height)
	{
		width=MathF.Max(320,width); height=MathF.Max(180,height);
		bool compact=width < 900 || height < 500;
		float margin=compact ? 8 : 16;
		float bottomWidth=MathF.Min(520,width*.46f), bottomHeight=compact ? 124 : 164;
		Vector4 bottom=new(margin,height-margin-bottomHeight,bottomWidth,bottomHeight);
		float column=(bottomWidth-36)/2;
		float left=margin+12, right=left+column+12;
		float firstRow=bottom.Y+bottomHeight-66, secondRow=bottom.Y+bottomHeight-34;
		return new(compact,
			new(margin,margin,MathF.Min(compact ? 250 : 350,width*.40f),compact ? 86 : 130),
			new(width-margin-MathF.Min(240,width*.31f),margin,MathF.Min(240,width*.31f),compact ? 192 : 252),
			bottom,new(left,firstRow,column,25),new(right,firstRow,column,25),new(left,secondRow,column,25),new(right,secondRow,column,25));
	}
}
