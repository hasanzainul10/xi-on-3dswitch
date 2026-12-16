/*
 * XI on Anything's 3DS builder for players without the XI: Forever Offline
 * launcher: one file to download. It fetches the newest 3DS source release
 * (the same archive the launcher installs), checks it against the release's
 * SHA256SUMS.txt, unpacks it into an xi3ds folder beside itself, and opens
 * the usual setup window (platforms\3ds\setup-3ds.bat). A later run fetches
 * again only when there is a newer release, and keeps what was built.
 *
 * tools/build_3ds_builder.py compiles it with the C# compiler that comes
 * with Windows (.NET Framework 4.8), so it needs nothing installed.
 */
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.IO.Compression;
using System.Net;
using System.Security.Cryptography;
using System.Text.RegularExpressions;
using System.Web.Script.Serialization;

static class Builder
{
	const string Releases =
		"https://api.github.com/repos/hasanzainul10/xi-on-3dswitch/releases";
	const string Asset = @"^xi-3ds-src-3ds-v[0-9.]+\.zip$";
	const string Sums = "SHA256SUMS.txt";
	const string Kept = ".release";

	static int Main()
	{
		Console.Title = "XI on Anything: 3DS builder";
		string here = AppDomain.CurrentDomain.BaseDirectory;
		string dir = Path.Combine(here, "xi3ds");
		try {
			ServicePointManager.SecurityProtocol =
				SecurityProtocolType.Tls12;
			Fetch(here, dir);
		} catch (Exception e) {
			Console.WriteLine();
			Console.WriteLine("Could not get the 3DS source: " +
					  e.Message);
			if (!File.Exists(Setup(dir))) {
				Console.WriteLine("Check the internet " +
						  "connection, then run this again.");
				Wait();
				return 1;
			}
			Console.WriteLine("Opening the copy already here.");
		}
		Console.WriteLine("Opening the setup window...");
		var start = new ProcessStartInfo(Setup(dir));
		start.WorkingDirectory = dir;
		start.UseShellExecute = true;
		Process.Start(start);
		return 0;
	}

	static string Setup(string dir)
	{
		return Path.Combine(dir, "platforms", "3ds", "setup-3ds.bat");
	}

	static void Wait()
	{
		Console.WriteLine("Press Enter to close.");
		Console.ReadLine();
	}

	static WebClient Client()
	{
		var web = new WebClient();
		/* GitHub's API refuses a request without one */
		web.Headers.Add("User-Agent", "xi3ds-builder");
		return web;
	}

	/* the newest 3DS release with a source archive: (tag, zip, sums) */
	static string[] Newest()
	{
		string json;
		using (var web = Client())
			json = web.DownloadString(Releases);
		var list = (object[])new JavaScriptSerializer()
			.DeserializeObject(json);
		foreach (Dictionary<string, object> release in list) {
			string tag = (string)release["tag_name"];
			if (!tag.StartsWith("3ds-v") || (bool)release["draft"])
				continue;
			string zip = null, sums = null, name = null;
			foreach (Dictionary<string, object> a in
				 (object[])release["assets"]) {
				string n = (string)a["name"];
				string url = (string)a["browser_download_url"];
				if (Regex.IsMatch(n, Asset)) {
					zip = url;
					name = n;
				} else if (n == Sums) {
					sums = url;
				}
			}
			if (zip != null && sums != null)
				return new[] { tag, zip, sums, name };
		}
		throw new Exception("no 3DS release has a source archive.");
	}

	static void Fetch(string here, string dir)
	{
		Console.WriteLine("Looking for the newest 3DS release...");
		string[] r = Newest();
		string tag = r[0], name = r[3];
		string want;
		using (var web = Client())
			want = Expected(web.DownloadString(r[2]), name);
		string kept = Path.Combine(dir, Kept);
		if (File.Exists(kept) && File.ReadAllText(kept).Trim() == want) {
			Console.WriteLine(tag + " is here already.");
			return;
		}
		string part = Path.Combine(here, name + ".part");
		Console.WriteLine("Downloading " + tag + " (" + name + ")...");
		using (var web = Client()) {
			web.DownloadProgressChanged += (s, e) => Console.Write(
				"\r  {0} of {1} MB ", e.BytesReceived >> 20,
				e.TotalBytesToReceive >> 20);
			web.DownloadFileTaskAsync(new Uri(r[1]), part).Wait();
		}
		Console.WriteLine();
		if (Sha256(part) != want) {
			File.Delete(part);
			throw new Exception(name + " does not match " + Sums +
					    ": it was not unpacked.");
		}
		Console.WriteLine("Unpacking into " + dir + "...");
		Unpack(part, here);
		File.Delete(part);
		File.WriteAllText(kept, want);
		Console.WriteLine(tag + " is ready.");
	}

	/* the archive's line in SHA256SUMS.txt: "<hash>  <name>" */
	static string Expected(string sums, string name)
	{
		foreach (string line in sums.Split('\n')) {
			string[] f = line.Trim().Split(new[] { ' ', '*' },
				StringSplitOptions.RemoveEmptyEntries);
			if (f.Length == 2 && f[1] == name)
				return f[0].ToLowerInvariant();
		}
		throw new Exception(Sums + " does not list " + name + ".");
	}

	static string Sha256(string path)
	{
		using (var sha = SHA256.Create())
		using (var f = File.OpenRead(path))
			return BitConverter.ToString(sha.ComputeHash(f))
				.Replace("-", "").ToLowerInvariant();
	}

	/*
	 * Every file over the one already there; what was built (build\)
	 * is not in the archive, so it stays
	 */
	static void Unpack(string zip, string into)
	{
		string root = Path.GetFullPath(into);
		using (var archive = ZipFile.OpenRead(zip)) {
			foreach (var entry in archive.Entries) {
				string path = Path.GetFullPath(
					Path.Combine(root, entry.FullName));
				if (!path.StartsWith(root,
						     StringComparison.OrdinalIgnoreCase))
					throw new Exception("the archive names a " +
							    "file outside its folder.");
				if (entry.FullName.EndsWith("/")) {
					Directory.CreateDirectory(path);
					continue;
				}
				Directory.CreateDirectory(
					Path.GetDirectoryName(path));
				entry.ExtractToFile(path, true);
			}
		}
	}
}
