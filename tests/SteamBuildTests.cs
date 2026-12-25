using System;
using MuseDashSteamPresence;
class SteamBuildTests
{
    static void Main()
    {
        var old = SteamBuild.FindProfile(SteamBuild.SupportedHash);
        var current = SteamBuild.FindProfile(SteamBuild.NovemberHash);
        if (old == null || current == null || old.Shared[2] == current.Shared[2]) throw new Exception("Build profiles missing or mixed.");
        if (current.Shared[2] != 0x88d020 || current.Engine[1] != 0x9a9b50 || current.Friends[0] != 0x798060) throw new Exception("Audited profile mismatch.");
        var december = SteamBuild.FindProfile(SteamBuild.DecemberHash);
        if (december == null || december.Shared.Length != 3 || december.Engine.Length != 2 ||
            december.Friends.Length != 2 || december.Shared[2] == current.Shared[2])
            throw new Exception("December profile missing or mixed.");
        var update = SteamBuild.FindProfile(SteamBuild.December23Hash);
        if (update == null || update.Shared.Length != 3 || update.Engine.Length != 2 ||
            update.Friends.Length != 2 || update.Shared[2] == december.Shared[2] ||
            update.Engine[0] == december.Engine[0] || update.Friends[0] == december.Friends[0])
            throw new Exception("December 23 profile missing or mixed.");
        foreach (string unknown in new string[] {null, "", new string('0',64), SteamBuild.NovemberHash.Substring(1)})
            if (SteamBuild.FindProfile(unknown) != null) throw new Exception("Unknown build was accepted.");
        Console.WriteLine("PASS: four Steam profiles selected; unknown/truncated hashes rejected.");
    }
}
