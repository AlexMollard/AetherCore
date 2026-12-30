use aethercore::{gameplay_script, ClipRef, Context, Result, Script, Vec3};

const DEER: &[&str] = &["Meadow deer walking part 0", "Meadow deer walking part 1", "Meadow deer walking part 2", "Meadow deer walking part 3", "Meadow deer walking part 4", "Meadow deer walking part 5", "Meadow deer walking part 6"];
const WOLF: &[&str] = &["Woodland wolf walking part 0", "Woodland wolf walking part 1", "Woodland wolf walking part 2", "Woodland wolf walking part 3"];
const FOX: &[&str] = &["Fox part 0"];

gameplay_script! { pub struct WildlifeWalker {
    pub center_x: f32 = 0.0,
    pub center_z: f32 = 0.0,
    pub radius_x: f32 = 1.0,
    pub radius_z: f32 = 1.0,
    pub phase: f32 = 0.0,
    pub speed: f32 = 1.0,
    pub species: i64 = 0,
    pub cycle: f32 = 0.0,
    pub travelling: bool = true,
    pub position: Vec3 = Vec3 { x: 0.0, y: 0.0, z: 0.0 }
} }

impl Script for WildlifeWalker {
    fn update(&mut self, ctx: &mut Context<'_>, delta: f32) -> Result {
        // Ten seconds of travel, then three of grazing/surveying. Split at phase
        // boundaries so even a long frame never moves during the resting interval.
        let mut remaining = delta.max(0.0);
        while remaining > 0.0 {
            let travelling = self.cycle < 10.0;
            let end = if travelling { 10.0 } else { 13.0 };
            let step = remaining.min(end - self.cycle);
            if travelling {
                let (sin, cos) = self.phase.sin_cos();
                let tangent = ((self.radius_x * sin).powi(2) + (self.radius_z * cos).powi(2)).sqrt();
                if tangent > 0.0 {
                    self.phase = (self.phase + step * self.speed / tangent).rem_euclid(std::f32::consts::TAU);
                }
            }
            self.cycle += step;
            remaining -= step;
            if self.cycle >= 13.0 { self.cycle = 0.0; }
        }
        let travelling = self.cycle < 10.0;
        if travelling != self.travelling {
            let (parts, clip) = match self.species {
                0 => (DEER, if travelling { 12 } else { 3 }),
                1 => (WOLF, if travelling { 11 } else { 5 }),
                _ => (FOX, if travelling { 1 } else { 0 }),
            };
            for name in parts {
                let part = ctx.find_entity(name)?;
                ctx.set_animation_clip(part, ClipRef::Index(clip), 0.2)?;
            }
            self.travelling = travelling;
        }
        let (sin, cos) = self.phase.sin_cos();
        let x = self.center_x + self.radius_x * cos;
        let z = self.center_z + self.radius_z * sin;
        // Look for the ground from just overhead, so a gentle slope is followed but a canopy is not.
        let above = Vec3 { x, y: self.position.y + 1.5, z };
        let ground = ctx.raycast_3d(above, Vec3 { x: 0.0, y: -1.0, z: 0.0 }, 6.0)?;
        self.position = Vec3 { x, y: ground.map_or(self.position.y, |hit| above.y - hit.distance), z };
        // All three source skeletons face +Z: head lies ahead of the tail.
        let yaw = (-self.radius_x * sin).atan2(self.radius_z * cos).to_degrees();
        ctx.set_position(ctx.entity(), self.position)?;
        ctx.set_euler(ctx.entity(), Vec3 { x: 0.0, y: yaw, z: 0.0 })
    }
}
