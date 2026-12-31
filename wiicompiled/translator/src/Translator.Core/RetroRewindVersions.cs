using System.Globalization;
using System.Text;
using System.Text.RegularExpressions;
using Translator.Core.IO;

namespace Translator.Core;

/// <summary>
/// mkw100: the Retro Rewind builds MKW100 supports and where their addresses moved, read from the
/// runtime's guest_abi/rr_versions.inc (the same file RrVersions compiles in). The runtime names
/// Retro Rewind addresses as in the first build; translate-mod picks the build from the Code.pul it
/// translates (<see cref="Detect"/>), moves the native index to that build's addresses
/// (<see cref="MapIndex"/>), keeps only that build's `build=` sites, and writes the build id into
/// the exe (kMkwRetroRewindBuild).
/// </summary>
public sealed partial class RetroRewindVersions
{
    public sealed record Build(int Id, string Sha1, int Version, string Name);

    /// <summary>The marker combine_pul.py writes into an RR + Item Fever module, then RR's digest.</summary>
    public const int CombinedMarkerOffset = 0xBFF00;
    public static readonly byte[] CombinedMarker = Encoding.ASCII.GetBytes("MKW100 RR+IF v1\0");

    private readonly Dictionary<uint, uint>[] _maps;

    private RetroRewindVersions(IReadOnlyList<Build> builds, Dictionary<uint, uint>[] maps)
    {
        Builds = builds;
        _maps = maps;
    }

    public IReadOnlyList<Build> Builds { get; }

    /// <summary>The build this run translates; null when the module is not a listed Retro Rewind build.</summary>
    public static Build? Current { get; set; }

    /// <summary>The table beside a runtime whose native sources live in <paramref name="nativeSourceDirectory"/>.</summary>
    public static string DefaultPath(string nativeSourceDirectory) =>
        Path.GetFullPath(Path.Combine(nativeSourceDirectory, "..", "include", "guest_abi", "rr_versions.inc"));

    public static RetroRewindVersions Load(string path)
    {
        var builds = new List<Build>();
        var rows = new List<uint[]>();
        foreach (var raw in TrackedFs.ReadLines(path))
        {
            var line = raw.Split("//", 2)[0].Trim();
            if (line.StartsWith("MKW_RR_BUILD(", StringComparison.Ordinal))
            {
                var match = BuildPattern().Match(line);
                if (!match.Success)
                    throw new InvalidDataException($"{path} has a malformed build: {raw.Trim()}");
                builds.Add(new Build(int.Parse(match.Groups["id"].Value, CultureInfo.InvariantCulture),
                    match.Groups["sha1"].Value.ToLowerInvariant(),
                    int.Parse(match.Groups["version"].Value, CultureInfo.InvariantCulture),
                    match.Groups["name"].Value));
            }
            else if (line.StartsWith("MKW_RR_ADDR(", StringComparison.Ordinal))
            {
                var match = AddrPattern().Match(line);
                if (!match.Success)
                    throw new InvalidDataException($"{path} has a malformed address row: {raw.Trim()}");
                rows.Add(match.Groups["cols"].Value.Split(',')
                    .Select(c => uint.Parse(c.Trim().Replace("0x", "", StringComparison.OrdinalIgnoreCase),
                        NumberStyles.HexNumber, CultureInfo.InvariantCulture))
                    .ToArray());
            }
        }
        if (builds.Count == 0 || builds[0].Id != 1)
            throw new InvalidDataException($"{path} lists no first build (id 1).");
        // One column per build, in build order: column k moves the first build's address to build k's.
        var maps = new Dictionary<uint, uint>[builds.Max(b => b.Id) + 1];
        for (var i = 0; i < maps.Length; i++) maps[i] = new Dictionary<uint, uint>();
        foreach (var row in rows)
        {
            if (row.Length != builds.Count)
                throw new InvalidDataException(
                    $"{path}: an address row has {row.Length} columns for {builds.Count} builds (0x{row[0]:X8}).");
            for (var k = 1; k < builds.Count; k++)
            {
                if (!maps[builds[k].Id].TryAdd(row[0], row[k]))
                    throw new InvalidDataException($"{path} lists 0x{row[0]:X8} twice.");
            }
        }
        return new RetroRewindVersions(builds, maps);
    }

    public Build? FromDigest(string sha1) =>
        Builds.FirstOrDefault(b => string.Equals(b.Sha1, sha1, StringComparison.OrdinalIgnoreCase));

    /// <summary>
    /// The Retro Rewind build a module's Kamek code is: itself, or the Retro Rewind part of a module
    /// combine_pul.py made (its marker holds the part's digest).
    /// </summary>
    public Build? Detect(ReadOnlySpan<byte> codeBlob, string codeSha1)
    {
        if (FromDigest(codeSha1) is { } own)
            return own;
        var at = CombinedMarkerOffset;
        if (codeBlob.Length >= at + CombinedMarker.Length + 20 &&
            codeBlob.Slice(at, CombinedMarker.Length).SequenceEqual(CombinedMarker))
            return FromDigest(Convert.ToHexString(codeBlob.Slice(at + CombinedMarker.Length, 20)).ToLowerInvariant());
        return null;
    }

    /// <summary>A first-build Retro Rewind address in <paramref name="build"/>; unlisted addresses stay.</summary>
    public uint Map(uint address, Build? build) =>
        build is not null && build.Id < _maps.Length && _maps[build.Id].TryGetValue(address, out var moved)
            ? moved
            : address;

    public RuntimeNativeIndex MapIndex(RuntimeNativeIndex index, Build? build) => build is null || build.Id == 1
        ? index
        : new RuntimeNativeIndex(
            index.Registrations.Select(entry => entry with { Address = Map(entry.Address, build) }).ToArray(),
            index.VoidStubAbis.Select(entry => entry with { Address = Map(entry.Address, build) }).ToArray(),
            index.Effects.Select(entry => entry with
            {
                Address = Map(entry.Address, build),
                Contract = entry.Contract with
                {
                    DirectCallTargets = entry.Contract.DirectCallTargets.Select(target => Map(target, build)).ToArray()
                }
            }).ToArray());

    /// <summary>The C++ translate-mod writes into the mod's sources: which build the exe was made from.</summary>
    public static string BuildSource(Build? build) =>
        "// Generated by translate-mod (Translator.Core RetroRewindVersions); do not edit.\n" +
        "#include <cstdint>\n" +
        $"// {(build is null ? "not a listed Retro Rewind build" : $"{build.Name}, Kamek code SHA-1 {build.Sha1}")}\n" +
        $"extern \"C\" const uint8_t kMkwRetroRewindBuild = {build?.Id ?? 0};\n";

    /// <summary>`build=PREFIX` on a site line: true when the line applies to <see cref="Current"/>.</summary>
    public static bool SiteApplies(string? buildTag) =>
        buildTag is null ||
        (Current is { } build && build.Sha1.StartsWith(buildTag, StringComparison.OrdinalIgnoreCase));

    [GeneratedRegex(@"^MKW_RR_BUILD\(\s*(?<id>\d+)\s*,\s*(?<sha1>[0-9a-fA-F]{40})\s*,\s*(?<version>\d+)\s*,\s*""(?<name>[^""]*)""\s*\)")]
    private static partial Regex BuildPattern();

    [GeneratedRegex(@"^MKW_RR_ADDR\((?<cols>\s*(?:0x)?[0-9a-fA-F]{8}\s*(?:,\s*(?:0x)?[0-9a-fA-F]{8}\s*)*)\)")]
    private static partial Regex AddrPattern();
}
