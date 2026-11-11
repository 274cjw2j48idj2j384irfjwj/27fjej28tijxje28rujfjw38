using System;
using System.Diagnostics;
using System.Runtime.InteropServices;
using System.Text;

namespace Inject
{
    public class InjectMethod
    {
        [DllImport("kernel32.dll")]
        public static extern IntPtr OpenProcess(int dwDesiredAccess, bool bInheritHandle, int dwProcessId);

        [DllImport("kernel32.dll", CharSet = CharSet.Auto)]
        public static extern IntPtr GetModuleHandle(string lpModuleName);

        [DllImport("kernel32", CharSet = CharSet.Ansi, ExactSpelling = true, SetLastError = true)]
        static extern IntPtr GetProcAddress(IntPtr hModule, string procName);

        [DllImport("kernel32.dll", SetLastError = true, ExactSpelling = true)]
        static extern IntPtr VirtualAllocEx(IntPtr hProcess, IntPtr lpAddress,
            uint dwSize, uint flAllocationType, uint flProtect);

        [DllImport("kernel32.dll", SetLastError = true)]
        static extern bool WriteProcessMemory(IntPtr hProcess, IntPtr lpBaseAddress, byte[] lpBuffer, uint nSize, out UIntPtr lpNumberOfBytesWritten);

        [DllImport("kernel32.dll")]
        static extern IntPtr CreateRemoteThread(IntPtr hProcess,
            IntPtr lpThreadAttributes, uint dwStackSize, IntPtr lpStartAddress, IntPtr lpParameter, uint dwCreationFlags, IntPtr lpThreadId);

        // privileges
        const int PROCESS_CREATE_THREAD = 0x0002;
        const int PROCESS_QUERY_INFORMATION = 0x0400;
        const int PROCESS_VM_OPERATION = 0x0008;
        const int PROCESS_VM_WRITE = 0x0020;
        const int PROCESS_VM_READ = 0x0010;

        // used for memory allocation
        const uint MEM_COMMIT = 0x00001000;
        const uint MEM_RESERVE = 0x00002000;
        const uint PAGE_READWRITE = 4;

        [DllImport("kernel32.dll", SetLastError = true)]
        static extern bool CloseHandle(IntPtr hObject);

        // LoadLibraryA in the game through a remote thread. csgo.exe is a 32 bit process, so this
        // loader must run as 32 bit (x86) too, else it reads the wrong LoadLibraryA address.
        public static int Inject(string dllpath, string procname)
        {
            if (IntPtr.Size != 4)
                throw new InvalidOperationException("The loader must be built as x86 (the game is 32 bit).");

            Process[] list = Process.GetProcessesByName(procname);
            if (list.Length == 0)
                throw new InvalidOperationException("The game process was not found.");

            IntPtr procHandle = OpenProcess(PROCESS_CREATE_THREAD | PROCESS_QUERY_INFORMATION | PROCESS_VM_OPERATION | PROCESS_VM_WRITE | PROCESS_VM_READ, false, list[0].Id);
            if (procHandle == IntPtr.Zero)
                throw new InvalidOperationException("Could not open the game (run the loader as administrator).");

            try
            {
                IntPtr loadLibraryAddr = GetProcAddress(GetModuleHandle("kernel32.dll"), "LoadLibraryA");
                byte[] path = Encoding.Default.GetBytes(dllpath + "\0");
                IntPtr mem = VirtualAllocEx(procHandle, IntPtr.Zero, (uint)path.Length, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
                if (mem == IntPtr.Zero)
                    throw new InvalidOperationException("Could not allocate memory in the game.");

                UIntPtr written;
                if (!WriteProcessMemory(procHandle, mem, path, (uint)path.Length, out written))
                    throw new InvalidOperationException("Could not write into the game.");

                IntPtr thread = CreateRemoteThread(procHandle, IntPtr.Zero, 0, loadLibraryAddr, mem, 0, IntPtr.Zero);
                if (thread == IntPtr.Zero)
                    throw new InvalidOperationException("Could not start the loading thread.");
                CloseHandle(thread);
            }
            finally
            {
                CloseHandle(procHandle);
            }
            return 0;
        }
    }
}
