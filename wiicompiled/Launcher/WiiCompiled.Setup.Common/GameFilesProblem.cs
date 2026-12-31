namespace WiiCompiled.Setup.Common;

/// <summary>
/// Says in plain words why a disc or its extracted files are not a supported Mario Kart Wii: another
/// region, another revision, or changed or damaged files. Launcher/NativeBuildFlags.ps1 and
/// Launcher/build-cache.sh say the same for the builds without an installer.
/// </summary>
public static class GameFilesProblem
{
    /// <summary>The region a game id's fourth letter stands for.</summary>
    public static string RegionName(string gameId) => gameId.Length >= 4
        ? char.ToUpperInvariant(gameId[3]) switch
        {
            'P' => "PAL",
            'E' => "NTSC-U",
            'J' => "NTSC-J",
            'K' => "NTSC-K",
            _ => "unknown",
        }
        : "unknown";

    private static string Describe(string gameId) => RegionName(gameId) switch
    {
        "PAL" => $"European, PAL ({gameId})",
        "NTSC-U" => $"American, NTSC-U ({gameId})",
        "NTSC-J" => $"Japanese, NTSC-J ({gameId})",
        "NTSC-K" => $"Korean, NTSC-K ({gameId})",
        _ => $"unknown region ({gameId})",
    };

    private static bool IsMarioKartWii(string gameId) => gameId.StartsWith("RMC", StringComparison.OrdinalIgnoreCase);

    private static string Needed(IEnumerable<string> supported) =>
        "Needed: an unmodified Mario Kart Wii disc, " + string.Join(" or ", supported.Select(Describe)) +
        ". MKW100 itself needs the European one, PAL (RMCP01).";

    /// <summary>The disc's own id is not one of the supported ones.</summary>
    public static string WrongDisc(string gameId, string title, IEnumerable<string> supported)
    {
        var releases = supported.ToList();
        var reason = !IsMarioKartWii(gameId)
            ? "This is not an original Mario Kart Wii disc. Mod discs often have an id of their own."
            : releases.Any(release => RegionName(release) == RegionName(gameId))
                ? "This Mario Kart Wii disc has a changed id, as mod discs often do."
                : "This Mario Kart Wii disc is from another region.";
        return $"{reason} Found: {(IsMarioKartWii(gameId) ? Describe(gameId) : gameId)}, title \"{title}\". {Needed(releases)}";
    }

    /// <summary>The extracted files are not those of the clean release. <paramref name="gameId"/> is the
    /// release they should be, or null when that is not known.</summary>
    public static string WrongFiles(string? gameId, string dataRoot, IEnumerable<string>? supported = null)
    {
        var releases = supported?.ToList() ?? [gameId!];
        var (discId, revision) = ReadHeader(dataRoot);
        var reason = discId is not null && !releases.Contains(discId, StringComparer.Ordinal)
            ? $"The game files are from another version: {(IsMarioKartWii(discId) ? Describe(discId) : discId)}."
            : revision > 0
                ? $"The game files are perhaps from another revision of the disc: {Describe(discId!)}, revision {revision}."
                : "The game files were changed or are damaged: the game was patched with a mod, or the disc image is a bad copy." +
                  (discId is null ? "" : $" The disc calls itself {Describe(discId)}.");
        return $"{reason} {Needed(releases)}";
    }

    private static (string? GameId, int Revision) ReadHeader(string dataRoot)
    {
        try
        {
            using var stream = File.OpenRead(Path.Combine(dataRoot, "sys", "boot.bin"));
            var header = new byte[8];
            stream.ReadExactly(header);
            return (System.Text.Encoding.ASCII.GetString(header, 0, 6), header[7]);
        }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException)
        {
            return (null, 0);
        }
    }
}
