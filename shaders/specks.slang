// Embers, drops, dust, leaves: where each one is. None is stored. Number n of an emitter is a function of n, the emitter and the
// time alone, so a run repeats, and any moment can be shown without those before it. At time 0 it is as if they had always run.
module specks;
import common;

public struct Emitter  // one entity with Particles, in one picture
{
    public float4 place[3];   // rows, from its space to the world
    public float4 area;       // of the box in which they start. w: turbulence, m/s
    public float4 velocity;   // with which they start, in its space. w: cosine of the most that one starts off that way
    public float4 falls;      // m/s2 in the world. w: seconds of its way that each is drawn as long as
    public float4 color;      // nits, or the albedo if `matt`
    public uint newest;       // number of the latest that may be born by now
    public uint seed;
    public uint first;        // place of the newest in the list of the light on them
    public uint matt;
    public float since;       // since the time for `newest` began, in intervals
    public float interval;    // seconds from one to the next, on average
    public float lifetime;
    public float size;

    float4 random(uint number, uint dimension)
    {
        uint h = hash(number + hash(seed + dimension));
        return float4(uint4(h, hash(h), hash(h + 1), hash(h + 2)) >> 8) / 16777216.0;
    }
    // The one that is `back` numbers older than the newest.
    public Speck speck(uint back)
    {
        Speck s;
        s.number = newest - back;
        float4 r = random(s.number, 0);
        s.age = (since + back - r.x) * interval;
        s.life = lifetime * (0.7 + 0.6 * r.y);
        s.at = float3(r.zw, random(s.number, 1).x) - 0.5;
        return s;
    }
    // Where it is at some age.
    public float3 position(Speck s, float age)
    {
        float4 r = random(s.number, 1);
        float speed = length(velocity.xyz), z = 1 - r.y * (1 - velocity.w), phi = 2 * kPi * r.z, across = sqrt(max(1 - z * z, 0));
        float3 axis = speed > 0 ? velocity.xyz / speed : float3(0, 1, 0), t, b;
        basis(axis, t, b);
        float3 along = t * (across * cos(phi)) + b * (across * sin(phi)) + axis * z;
        float3 world = transform_point(place, s.at * area.xyz + along * (speed * age)) + falls.xyz * (0.5 * age * age);
        if (area.w <= 0) return world;
        // Two waves for each axis, a slow and a quick one, whose speeds add up to the turbulence (root mean square).
        for (uint i = 0; i < 2; ++i)
        {
            float4 wave = random(s.number, 2 + i);
            float turns = i == 0 ? 2 + 3 * wave.w : 6 + 6 * wave.w;
            float3 phase = 2 * kPi * wave.xyz;
            world += (cos(phase) - cos(turns * age + phase)) * (area.w / (sqrt(3.0) * turns));
        }
        return world;
    }
}
public struct Speck
{
    public float3 at;  // where in the box it started
    public float age, life;
    public uint number;
    public bool alive() { return age >= 0 && age < life; }
}
