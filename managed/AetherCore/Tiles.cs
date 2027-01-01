using System.Numerics;

namespace AetherCore;

/// <summary>
/// Read and change a tilemap while the game runs: breakable walls, doors, digging. Places are
/// world points and tiles are tileset indices, as in the Tile Palette. A change lasts until the
/// next Scene.Load or Stop and is never saved to the project.
/// </summary>
public static class Tiles
{
    /// <summary>The tile at a world point, or -1 where there is none.</summary>
    public static int Get(Entity tilemap, Vector2 point, int layer = 0) => Native.aether_tiles_get(tilemap.Id, point, layer);

    /// <summary>Put a tile at a world point, replacing what is there. Its collision follows on the next
    /// physics step. False if the entity has no tilemap, or the layer or tile does not exist.</summary>
    public static bool Set(Entity tilemap, Vector2 point, int tile, int layer = 0) => tile >= 0 && Native.aether_tiles_set(tilemap.Id, point, tile, layer) != 0;

    /// <summary>Remove the tile at a world point. False if the entity has no tilemap or no such layer.</summary>
    public static bool Clear(Entity tilemap, Vector2 point, int layer = 0) => Native.aether_tiles_set(tilemap.Id, point, -1, layer) != 0;
}
