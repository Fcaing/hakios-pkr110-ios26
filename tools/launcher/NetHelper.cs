using System;
using System.Collections.Generic;
using System.IO;
using System.Net;
using System.Text;
using System.Text.RegularExpressions;
using System.Threading;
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
            ServicePointManager.DefaultConnectionLimit = 64;
            ServicePointManager.Expect100Continue = false;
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

        public static long ParseContentRangeTotal(string contentRange)
        {
            if (string.IsNullOrEmpty(contentRange)) return -1L;
            Match m = Regex.Match(contentRange, @"/(\d+)\s*$");
            if (!m.Success) return -1L;
            long val;
            return long.TryParse(m.Groups[1].Value, out val) ? val : -1L;
        }

        private static long ProbeRangeTotalBytes(string url)
        {
            try
            {
                HttpWebRequest req = (HttpWebRequest)WebRequest.Create(url);
                req.Method = "GET";
                req.UserAgent = "hakios-pkr110-ios26-launcher/1.0";
                req.AllowAutoRedirect = true;
                req.Timeout = 20000;
                req.ReadWriteTimeout = 20000;
                req.AddRange(0, 0);
                using (HttpWebResponse resp = (HttpWebResponse)req.GetResponse())
                {
                    if (resp.StatusCode == HttpStatusCode.PartialContent)
                    {
                        string cr = resp.Headers["Content-Range"];
                        return ParseContentRangeTotal(cr);
                    }
                    return -1L;
                }
            }
            catch
            {
                return -1L;
            }
        }

        private static bool LoadMeta(string metaPath, string expectedUrl, long expectedTotal, int expectedChunk, out byte[] bitmap)
        {
            bitmap = null;
            int chunks = (int)((expectedTotal + expectedChunk - 1) / expectedChunk);
            try
            {
                if (!File.Exists(metaPath)) return false;
                byte[] all = File.ReadAllBytes(metaPath);
                string headerEnd = "\n---BITS---\n";
                byte[] marker = Encoding.UTF8.GetBytes(headerEnd);
                int idx = -1;
                for (int i = 0; i <= all.Length - marker.Length; i++)
                {
                    bool eq = true;
                    for (int j = 0; j < marker.Length; j++) { if (all[i + j] != marker[j]) { eq = false; break; } }
                    if (eq) { idx = i; break; }
                }
                if (idx < 0) return false;
                string hdr = Encoding.UTF8.GetString(all, 0, idx);
                int bitsStart = idx + marker.Length;
                if (all.Length - bitsStart != chunks) return false;
                string mUrl = ""; long mTot = 0; int mChk = 0;
                foreach (string ln in hdr.Split(new char[] { '\r', '\n' }, StringSplitOptions.RemoveEmptyEntries))
                {
                    if (ln.StartsWith("url=", StringComparison.Ordinal)) mUrl = ln.Substring(4);
                    else if (ln.StartsWith("total=", StringComparison.Ordinal)) long.TryParse(ln.Substring(6), out mTot);
                    else if (ln.StartsWith("chunk=", StringComparison.Ordinal)) int.TryParse(ln.Substring(6), out mChk);
                }
                if (mTot != expectedTotal || mChk != expectedChunk) return false;
                if (!string.IsNullOrEmpty(expectedUrl) && !string.Equals(mUrl, expectedUrl, StringComparison.Ordinal)) return false;
                bitmap = new byte[chunks];
                Buffer.BlockCopy(all, bitsStart, bitmap, 0, chunks);
                return true;
            }
            catch { return false; }
        }

        private static void SaveMeta(string metaPath, string url, long total, int chunkSize, byte[] bitmap)
        {
            byte[] hdr = Encoding.UTF8.GetBytes(string.Format("url={0}\ntotal={1}\nchunk={2}\n---BITS---\n", url, total, chunkSize));
            byte[] all = new byte[hdr.Length + bitmap.Length];
            Buffer.BlockCopy(hdr, 0, all, 0, hdr.Length);
            Buffer.BlockCopy(bitmap, 0, all, hdr.Length, bitmap.Length);
            string tmp = metaPath + ".tmp";
            File.WriteAllBytes(tmp, all);
            if (File.Exists(metaPath)) File.Delete(metaPath);
            File.Move(tmp, metaPath);
        }

        public static void DownloadFile(string url, string destPath, Action<long, long> onProgress, Action<string> onLog)
        {
            Action<long, long, double> wrap = null;
            if (onProgress != null) wrap = delegate(long d, long t, double spd) { onProgress(d, t); };
            DownloadFile(url, destPath, wrap, onLog, 1);
        }

        public static void DownloadFile(string url, string destPath, Action<long, long, double> onProgressSpeed, Action<string> onLog, int threads)
        {
            string dir = Path.GetDirectoryName(destPath);
            if (!string.IsNullOrEmpty(dir) && !Directory.Exists(dir))
                Directory.CreateDirectory(dir);

            if (threads > 1)
            {
                long rangeTotal = ProbeRangeTotalBytes(url);
                if (rangeTotal >= 16L * 1024L * 1024L)
                {
                    DownloadFileMultithreaded(url, destPath, rangeTotal, threads, onProgressSpeed, onLog);
                    return;
                }
                if (onLog != null) onLog("[提示] 服务器未启用 Range 分片或文件较小，自动回退单线程断点续传...");
            }
            DownloadFileSingle(url, destPath, onProgressSpeed, onLog);
        }

        private static void DownloadFileSingle(string url, string destPath, Action<long, long, double> onProgressSpeed, Action<string> onLog)
        {
            string tmpPath = destPath + ".part";
            long existing = File.Exists(tmpPath) ? new FileInfo(tmpPath).Length : 0L;

            HttpWebRequest req = (HttpWebRequest)WebRequest.Create(url);
            req.Method = "GET";
            req.UserAgent = "hakios-pkr110-ios26-launcher/1.0";
            req.AllowAutoRedirect = true;
            req.Timeout = 30000;
            req.ReadWriteTimeout = 60000;
            if (existing > 0) req.AddRange(existing);

            DateTime tStart = DateTime.UtcNow;
            long startBytes = existing;
            using (HttpWebResponse resp = (HttpWebResponse)req.GetResponse())
            {
                bool resumed = (resp.StatusCode == HttpStatusCode.PartialContent && existing > 0);
                long total = resp.ContentLength > 0 ? (resumed ? existing + resp.ContentLength : resp.ContentLength) : -1L;
                FileMode fm = resumed ? FileMode.Append : FileMode.Create;
                long done = resumed ? existing : 0L;
                if (!resumed) startBytes = 0L;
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
                        if (onProgressSpeed != null && (DateTime.Now - lastReport).TotalMilliseconds >= 250)
                        {
                            double el = Math.Max(0.05, (DateTime.UtcNow - tStart).TotalSeconds);
                            onProgressSpeed(done, total, (done - startBytes) / el);
                            lastReport = DateTime.Now;
                        }
                    }
                    if (onProgressSpeed != null)
                    {
                        double el = Math.Max(0.05, (DateTime.UtcNow - tStart).TotalSeconds);
                        onProgressSpeed(done, total, (done - startBytes) / el);
                    }
                }
            }
            if (File.Exists(destPath)) File.Delete(destPath);
            File.Move(tmpPath, destPath);
        }

        private static void DownloadFileMultithreaded(string url, string destPath, long totalBytes, int threads, Action<long, long, double> onProgressSpeed, Action<string> onLog)
        {
            const int chunkSize = 8 * 1024 * 1024; // 8 MiB per slice
            int chunkCount = (int)((totalBytes + chunkSize - 1) / chunkSize);
            int workerCount = Math.Max(1, Math.Min(threads, chunkCount));
            string tmpPath = destPath + ".part";
            string metaPath = destPath + ".pkrpart.meta";

            byte[] bitmap;
            bool resumed = false;
            if (File.Exists(tmpPath) && new FileInfo(tmpPath).Length == totalBytes && LoadMeta(metaPath, url, totalBytes, chunkSize, out bitmap))
            {
                resumed = true;
            }
            else
            {
                bitmap = new byte[chunkCount];
                using (FileStream fs = new FileStream(tmpPath, FileMode.Create, FileAccess.Write, FileShare.ReadWrite))
                {
                    fs.SetLength(totalBytes);
                }
                SaveMeta(metaPath, url, totalBytes, chunkSize, bitmap);
            }

            Queue<int> queue = new Queue<int>();
            long doneBytes = 0L;
            int doneChunks = 0;
            for (int i = 0; i < chunkCount; i++)
            {
                long cLen = Math.Min((long)chunkSize, totalBytes - ((long)i * chunkSize));
                if (bitmap[i] == 1) { doneBytes += cLen; doneChunks++; }
                else queue.Enqueue(i);
            }

            if (onLog != null)
            {
                if (resumed)
                    onLog(string.Format("[续传] 启用 {0} 线程并发续传（已完成 {1}/{2} 片，{3:0.0} / {4:0.0} MiB）", workerCount, doneChunks, chunkCount, doneBytes / 1048576.0, totalBytes / 1048576.0));
                else
                    onLog(string.Format("[并发下载] 启用 {0} 线程 HTTP Range 下载（共 {1} 片 × 8 MiB，总计 {2:0.0} MiB）", workerCount, chunkCount, totalBytes / 1048576.0));
            }

            if (queue.Count == 0)
            {
                try { if (File.Exists(metaPath)) File.Delete(metaPath); } catch { }
                if (File.Exists(destPath)) File.Delete(destPath);
                File.Move(tmpPath, destPath);
                if (onProgressSpeed != null) onProgressSpeed(totalBytes, totalBytes, 0);
                return;
            }

            object qLock = new object();
            object mLock = new object();
            Exception fatalErr = null;
            DateTime startTime = DateTime.UtcNow;
            long sessionBytes = 0L;
            long currentDone = doneBytes;
            bool stopReport = false;
            int[] backoffsMs = new int[] { 1000, 2000, 4000, 8000 };

            Thread reporter = null;
            if (onProgressSpeed != null)
            {
                reporter = new Thread(delegate() {
                    while (!stopReport)
                    {
                        double el = Math.Max(0.1, (DateTime.UtcNow - startTime).TotalSeconds);
                        long d = Interlocked.Read(ref currentDone);
                        long s = Interlocked.Read(ref sessionBytes);
                        onProgressSpeed(d, totalBytes, s / el);
                        Thread.Sleep(250);
                    }
                });
                reporter.IsBackground = true;
                reporter.Start();
            }

            Thread[] workers = new Thread[workerCount];
            for (int w = 0; w < workerCount; w++)
            {
                workers[w] = new Thread(delegate() {
                    byte[] buf = new byte[131072];
                    while (true)
                    {
                        if (fatalErr != null) return;
                        int idx;
                        lock (qLock)
                        {
                            if (queue.Count == 0) return;
                            idx = queue.Dequeue();
                        }
                        long offset = (long)idx * chunkSize;
                        long length = Math.Min((long)chunkSize, totalBytes - offset);
                        long endPos = offset + length - 1;
                        bool chunkOk = false;
                        Exception lastEx = null;

                        for (int attempt = 1; attempt <= 5 && fatalErr == null; attempt++)
                        {
                            long chunkReadThisTry = 0L;
                            try
                            {
                                HttpWebRequest req = (HttpWebRequest)WebRequest.Create(url);
                                req.Method = "GET";
                                req.UserAgent = "hakios-pkr110-ios26-launcher/1.0";
                                req.AllowAutoRedirect = true;
                                req.Timeout = 30000;
                                req.ReadWriteTimeout = 60000;
                                req.AddRange(offset, endPos);

                                using (HttpWebResponse resp = (HttpWebResponse)req.GetResponse())
                                {
                                    if (resp.StatusCode != HttpStatusCode.PartialContent)
                                        throw new IOException("Expected HTTP 206, got " + (int)resp.StatusCode);
                                    using (Stream src = resp.GetResponseStream())
                                    using (FileStream dst = new FileStream(tmpPath, FileMode.Open, FileAccess.Write, FileShare.ReadWrite))
                                    {
                                        dst.Seek(offset, SeekOrigin.Begin);
                                        long rem = length;
                                        while (rem > 0)
                                        {
                                            int want = (int)Math.Min((long)buf.Length, rem);
                                            int n = src.Read(buf, 0, want);
                                            if (n <= 0) throw new EndOfStreamException("Unexpected EOF in slice " + idx);
                                            dst.Write(buf, 0, n);
                                            rem -= n;
                                            chunkReadThisTry += n;
                                            Interlocked.Add(ref currentDone, n);
                                            Interlocked.Add(ref sessionBytes, n);
                                        }
                                    }
                                }
                                chunkOk = true;
                                break;
                            }
                            catch (Exception ex)
                            {
                                lastEx = ex;
                                if (chunkReadThisTry > 0)
                                {
                                    Interlocked.Add(ref currentDone, -chunkReadThisTry);
                                    Interlocked.Add(ref sessionBytes, -chunkReadThisTry);
                                }
                                if (attempt < 5)
                                {
                                    Thread.Sleep(backoffsMs[Math.Min(attempt - 1, backoffsMs.Length - 1)]);
                                }
                            }
                        }

                        if (!chunkOk)
                        {
                            lock (qLock) { if (fatalErr == null) fatalErr = new IOException(string.Format("分片 {0}/{1} 重试 5 次仍失败: {2}", idx + 1, chunkCount, lastEx != null ? lastEx.Message : "unknown"), lastEx); }
                            return;
                        }
                        lock (mLock)
                        {
                            bitmap[idx] = 1;
                            SaveMeta(metaPath, url, totalBytes, chunkSize, bitmap);
                        }
                    }
                });
                workers[w].IsBackground = true;
                workers[w].Start();
            }

            foreach (Thread t in workers) t.Join();
            stopReport = true;
            if (reporter != null) reporter.Join(1000);

            if (fatalErr != null) throw fatalErr;
            for (int i = 0; i < chunkCount; i++)
            {
                if (bitmap[i] != 1) throw new IOException("下载校验未通过：分片 " + (i + 1) + " 未完成（下次可自动续传）。");
            }
            if (new FileInfo(tmpPath).Length != totalBytes)
                throw new IOException("下载校验未通过：文件大小不匹配。");

            if (onProgressSpeed != null)
            {
                double el = Math.Max(0.1, (DateTime.UtcNow - startTime).TotalSeconds);
                onProgressSpeed(totalBytes, totalBytes, Interlocked.Read(ref sessionBytes) / el);
            }
            try { if (File.Exists(metaPath)) File.Delete(metaPath); } catch { }
            if (File.Exists(destPath)) File.Delete(destPath);
            File.Move(tmpPath, destPath);
            if (onLog != null) onLog(string.Format("[完成] {0} 线程并发下载并校验完成（{1:0.0} MiB）", workerCount, totalBytes / 1048576.0));
        }

        public static int RunSelfTest()
        {
            if (ParseContentRangeTotal("bytes 0-0/10737418240") != 10737418240L)
            {
                Console.WriteLine("NETHELPER FAIL: ParseContentRangeTotal"); return 10;
            }
            if (ParseContentRangeTotal("invalid") != -1L)
            {
                Console.WriteLine("NETHELPER FAIL: ParseContentRangeTotal invalid"); return 10;
            }
            string tmpDir = Path.Combine(Path.GetTempPath(), "pkr110_nh_test_" + Guid.NewGuid().ToString("N"));
            try
            {
                Directory.CreateDirectory(tmpDir);
                string meta = Path.Combine(tmpDir, "test.pkrpart.meta");
                byte[] bits = new byte[] { 1, 0, 1, 0 };
                SaveMeta(meta, "https://example.com/a.ipsw", 4L * 8 * 1024 * 1024, 8 * 1024 * 1024, bits);
                byte[] loaded;
                if (!LoadMeta(meta, "https://example.com/a.ipsw", 4L * 8 * 1024 * 1024, 8 * 1024 * 1024, out loaded))
                {
                    Console.WriteLine("NETHELPER FAIL: LoadMeta returned false"); return 10;
                }
                if (loaded.Length != 4 || loaded[0] != 1 || loaded[1] != 0 || loaded[2] != 1 || loaded[3] != 0)
                {
                    Console.WriteLine("NETHELPER FAIL: bitmap mismatch"); return 10;
                }
                if (LoadMeta(meta, "https://example.com/other.ipsw", 4L * 8 * 1024 * 1024, 8 * 1024 * 1024, out loaded))
                {
                    Console.WriteLine("NETHELPER FAIL: LoadMeta should reject URL mismatch"); return 10;
                }
            }
            finally
            {
                try { if (Directory.Exists(tmpDir)) Directory.Delete(tmpDir, true); } catch { }
            }
            Console.WriteLine("NETHELPER MULTITHREAD SELF-TEST OK");
            return 0;
        }
    }
}
