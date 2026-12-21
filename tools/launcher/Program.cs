using System;
using System.IO;
using System.Text;
using System.Windows.Forms;

namespace Pkr110Launcher
{
    static class Program
    {
        [STAThread]
        static int Main(string[] args)
        {
            string repoRoot = AppDomain.CurrentDomain.BaseDirectory.TrimEnd('\\');
            if (args != null && args.Length > 0 && string.Equals(args[0], "--self-test", StringComparison.OrdinalIgnoreCase))
            {
                try
                {
                    StreamWriter sw = new StreamWriter(Console.OpenStandardOutput(), new UTF8Encoding(false));
                    sw.AutoFlush = true;
                    Console.SetOut(sw);
                }
                catch { }
                return StepEngine.RunSelfTest(repoRoot);
            }

            Application.EnableVisualStyles();
            Application.SetCompatibleTextRenderingDefault(false);
            Application.Run(new MainForm(repoRoot));
            return 0;
        }
    }
}
