using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using Translator.Core.Disassembly;
using Translator.Core.Lifting;
using Xunit;

namespace Translator.Tests;

/// <summary>mkw100: sites for more than 255 racers and for karts on several threads stay out of the packs.</summary>
[Collection("mkw100 site lists")]
public class BaseGameOnlySitesTests
{
    private const uint Site = 0x805725F8;

    private static ArrayOverflowSites Load(params string[] lines)
    {
        var path = Path.GetTempFileName();
        File.WriteAllLines(path, lines);
        try
        {
            return ArrayOverflowSites.Load(path);
        }
        finally
        {
            File.Delete(path);
        }
    }

    [Fact]
    public void APackKeepsOnlyTheSitesItUses()
    {
        var sites = Load("0x80F31000  0  scale  4  0x0", "0x80F31004  0  wbyte  0  0x0", "0x80F31008  0  wtrunc  0  0x0",
            "0x80F3100C  0  wclear  0  0x0", "0x80F31010  0  scratch  0  0x0");
        Assert.Equal(5, sites.Count);
        var left = Assert.Single(sites.Where(s => !ArrayOverflowSites.IsBaseGameOnly(s.Kind)).All);
        Assert.Equal(0x80F31000u, left.Address);
    }

    /// <summary>Item Fever has an instruction of its own where the game loads a racer id.</summary>
    [Fact]
    public void APacksOwnInstructionAtSuchASiteIsLeftAlone()
    {
        var sites = Load($"0x{Site:X8}  0  wbyte  0  0x0");
        var own = PpcInstruction.Synthetic(Site, (14u << 26) | (3u << 21) | (4u << 16) | 8u, "addi",
            new PpcOperand[] { new PpcRegisterOperand("r3", 3), new PpcRegisterOperand("r4", 4), new PpcImmediateOperand(8) });
        var code = new List<PpcInstruction> { own, PpcInstruction.Synthetic(Site + 4, 0x4E800020, "blr", Array.Empty<PpcOperand>()) };
        var previous = ArrayOverflowSites.Current;
        try
        {
            ArrayOverflowSites.Current = sites;
            Assert.Throws<InvalidOperationException>(() => new PpcLifter().Lift(code));
            ArrayOverflowSites.Current = sites.Where(s => !ArrayOverflowSites.IsBaseGameOnly(s.Kind));
            Assert.Single(new PpcLifter().Lift(code)[0].Ir);
        }
        finally
        {
            ArrayOverflowSites.Current = previous;
        }
    }
}
