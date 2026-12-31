using System.Collections.Generic;
using System.IO;
using System.Linq;
using Translator.Core.Disassembly;
using Translator.Core.Ir;
using Translator.Core.Lifting;
using Xunit;

namespace Translator.Tests;

/// <summary>mkw100: scratch sites (memory of the karts' update code, one copy per thread).</summary>
[Collection("mkw100 site lists")]
public class KartScratchSitesTests
{
    private const uint Site = 0x80F31000;

    private static PpcInstruction D(uint op, string mnemonic, int rd, int ra, short disp)
    {
        var word = (op << 26) | ((uint)rd << 21) | ((uint)ra << 16) | (ushort)disp;
        var operands = op == 14
            ? new PpcOperand[] { new PpcRegisterOperand($"r{rd}", rd), new PpcRegisterOperand($"r{ra}", ra), new PpcImmediateOperand(disp) }
            : new PpcOperand[] { new PpcRegisterOperand($"r{rd}", rd), new PpcDisplacementOperand(disp, $"r{ra}", ra) };
        return PpcInstruction.Synthetic(Site, word, mnemonic, operands);
    }

    private static IReadOnlyList<IrInstruction> Lift(PpcInstruction ins)
    {
        var path = Path.GetTempFileName();
        File.WriteAllText(path, $"0x{Site:X8}  0  scratch  0  0x0\n");
        var previous = ArrayOverflowSites.Current;
        ArrayOverflowSites.Current = ArrayOverflowSites.Load(path);
        try
        {
            var blr = PpcInstruction.Synthetic(ins.Address + 4, 0x4E800020, "blr", System.Array.Empty<PpcOperand>());
            return new PpcLifter().Lift(new List<PpcInstruction> { ins, blr })[0].Ir;
        }
        finally
        {
            ArrayOverflowSites.Current = previous;
            File.Delete(path);
        }
    }

    private static void IsMove(IrInstruction ir, string register, string helper)
    {
        var call = Assert.IsType<IrCall>(ir);
        Assert.Equal(register, call.Destination);
        Assert.Equal(helper, call.Target);
        Assert.Equal(register, Assert.Single(call.Arguments).RegisterName);
    }

    [Fact]
    public void AStoreMovesItsBaseAndPutsItBack()
    {
        var ir = Lift(D(36, "stw", 6, 5, 0x304));
        IsMove(ir[0], "r5", ArrayOverflowSites.KartScratchHelper);
        Assert.Contains(ir, i => i is IrStore);
        IsMove(ir[^1], "r5", ArrayOverflowSites.KartScratchBackHelper);
    }

    [Fact]
    public void ALoadIntoItsBaseKeepsTheLoadedValue()
    {
        var ir = Lift(D(32, "lwz", 3, 3, 0x3C10));
        IsMove(ir[0], "r3", ArrayOverflowSites.KartScratchHelper);
        Assert.DoesNotContain(ir, i => i is IrCall c && c.Target == ArrayOverflowSites.KartScratchBackHelper);
    }

    [Fact]
    public void AnAddressIsMovedOnce()
    {
        var ir = Lift(D(14, "addi", 5, 5, 0x38D8));
        IsMove(ir[^1], "r5", ArrayOverflowSites.KartScratchHelper);
        Assert.Single(ir.OfType<IrCall>());
    }
}
