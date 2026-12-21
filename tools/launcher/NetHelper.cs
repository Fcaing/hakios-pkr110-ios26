using System;
using System.Collections.Generic;
using System.IO;
using System.Net;
using System.Text;
using System.Text.RegularExpressions;
using System.Web.Script.Serialization;

namespace Pkr110Launcher
{
    public class RemoteAssetInfo
    {
        public string Name;
        public string Version;
        public string Url;
        public long SizeBytes;
        public string Note;
    }

    public static class NetHelper
    {
        static NetHelper()
        {
            ServicePointManager.SecurityProtocol = (SecurityProtocolType)3072; // TLS 1.2
        }

        private static string HttpGet(string url)
        {
            HttpWebRequest req = (HttpWebRequest)WebRequest.Create(url);
            req.Method = "GET";
            req.UserAgent = "hakios-pkr110-ios26-launcher/1.0";
            req.Timeout = 20000;
            req.ReadWriteTimeout = 20000;
            using (HttpWebResponse resp = (HttpWebResponse)req.GetResponse())
            using (StreamReader sr = new StreamReader(resp.GetResponseStream(), Encoding.UTF8))
            {
                return sr.ReadToEnd();
            }
        }

        public static RemoteAssetInfo QueryIpswInfo()
        {
            string[] candidates = new string[] {
                "https://api.ipsw.me/v4/ipsw/iPhone18,3/23G90",
                "https://api.ipsw.me/v4/ipsw/iPhone18,1/23G90"
            };
            JavaScriptSerializer ser = new JavaScriptSerializer();
            foreach (string api in candidates)
            {
                try
                {
                    string json = HttpGet(api);
                    Dictionary<string, object> obj = ser.Deserialize<Dictionary<string, object>>(json);
                    if (obj != null && obj.ContainsKey("url"))
                    {
                        RemoteAssetInfo info = new RemoteAssetInfo();
                        info.Name = Path.GetFileName(new Uri(Convert.ToString(obj["url"])).AbsolutePath);
                        info.Version = Convert.ToString(obj.ContainsKey("version") ? obj["version"] : "26.6.2");
                        info.Url = Convert.ToString(obj["url"]);
                        info.SizeBytes = obj.ContainsKey("filesize") ? Convert.ToInt64(obj["filesize"]) : 0L;
                        info.Note = "官方 Apple CDN（build 23G90）";
                        return info;
                    }
                }
                catch { }
            }
            return null;
        }

        public static RemoteAssetInfo QueryTwrpRelease(string androidVer)
        {
            string[] repos = new string[] {
                "https://api.github.com/repos/kmiit/twrp_device_oplus_sm87xx/releases"
            };
            JavaScriptSerializer ser = new JavaScriptSerializer();
            string major = "";
            if (!string.IsNullOrEmpty(androidVer))
            {
                Match m = Regex.Match(androidVer, @"^\d+");
                if (m.Success) major = m.Value;
            }
            foreach (string api in repos)
            {
                try
                {
                    string json = HttpGet(api);
                    object[] rels = ser.Deserialize<object[]>(json);
                    if (rels == null) continue;
                    RemoteAssetInfo fallback = null;
                    foreach (object rObj in rels)
                    {
                        Dictionary<string, object> rel = rObj as Dictionary<string, object>;
                        if (rel == null || !rel.ContainsKey("assets")) continue;
                        string tag = Convert.ToString(rel.ContainsKey("tag_name") ? rel["tag_name"] : "");
                        object[] assets = rel["assets"] as object[];
                        if (assets == null) continue;
                        foreach (object aObj in assets)
                        {
                            Dictionary<string, object> a = aObj as Dictionary<string, object>;
                            if (a == null) continue;
                            string name = Convert.ToString(a.ContainsKey("name") ? a["name"] : "");
                            if (!name.EndsWith(".img", StringComparison.OrdinalIgnoreCase)) continue;
                            RemoteAssetInfo item = new RemoteAssetInfo();
                            item.Name = name;
                            item.Version = tag;
                            item.Url = Convert.ToString(a["browser_download_url"]);
                            item.SizeBytes = a.ContainsKey("size") ? Convert.ToInt64(a["size"]) : 0L;
                            item.Note = "GitHub Release（" + tag + "）";
                            if (!string.IsNullOrEmpty(major) && (name.Contains(major) || tag.Contains(major)))
                                return item;
                            if (fallback == null) fallback = item;
                        }
                    }
                    if (fallback != null) return fallback;
                }
                catch { }
            }
            return null;
        }

        public static void DownloadFile(string url, string destPath, Action<long, long> onProgress, Action<string> onLog)
        {
            string dir = Path.GetDirectoryName(destPath);
            if (!string.IsNullOrEmpty(dir) && !Directory.Exists(dir))
                Directory.CreateDirectory(dir);

            string tmpPath = destPath + ".part";
            long existing = File.Exists(tmpPath) ? new FileInfo(tmpPath).Length : 0L;

            HttpWebRequest req = (HttpWebRequest)WebRequest.Create(url);
            req.Method = "GET";
            req.UserAgent = "hakios-pkr110-ios26-launcher/1.0";
            req.AllowAutoRedirect = true;
            req.Timeout = 30000;
            req.ReadWriteTimeout = 60000;
            if (existing > 0) req.AddRange(existing);

            using (HttpWebResponse resp = (HttpWebResponse)req.GetResponse())
            {
                bool resumed = (resp.StatusCode == HttpStatusCode.PartialContent && existing > 0);
                long total = resp.ContentLength > 0 ? (resumed ? existing + resp.ContentLength : resp.ContentLength) : -1L;
                FileMode fm = resumed ? FileMode.Append : FileMode.Create;
                long done = resumed ? existing : 0L;
                if (onLog != null)
                    onLog(resumed ? ("检测到断点，从 " + (done / (1024 * 1024)) + " MiB 续传...") : ("开始下载: " + url));

                byte[] buf = new byte[65536];
                using (Stream src = resp.GetResponseStream())
                using (FileStream dst = new FileStream(tmpPath, fm, FileAccess.Write, FileShare.None))
                {
                    int n;
                    DateTime lastReport = DateTime.MinValue;
                    while ((n = src.Read(buf, 0, buf.Length)) > 0)
                    {
                        dst.Write(buf, 0, n);
                        done += n;
                        if (onProgress != null && (DateTime.Now - lastReport).TotalMilliseconds >= 250)
                        {
                            onProgress(done, total);
                            lastReport = DateTime.Now;
                        }
                    }
                    if (onProgress != null) onProgress(done, total);
                }
            }
            if (File.Exists(destPath)) File.Delete(destPath);
            File.Move(tmpPath, destPath);
        }
    }
}
