# Microsoft's ConPTY, newer than the one in Windows

| | |
|---|---|
| Package | `Microsoft.Windows.Console.ConPTY` 1.25.261109001, from nuget.org |
| Source | https://github.com/microsoft/terminal |
| `conpty.dll` | from `runtimes\win-x64\native\`, SHA-256 `e971856f89748dc3b458125e9afdd79b5e9574a7c937676116d3cbbd3b71f492` |
| `OpenConsole.exe` | from `build\native\runtimes\x64\`, SHA-256 `b17e48b07ef153b420f0a6e178bacd31fb4c3390e21ae746586213fc0719a775` |

Both were signed by Microsoft Corporation (Authenticode valid) when added.
`build.bat` copies them next to `berth.exe`. Without them, or with
`conpty = system`, berth uses the ConPTY that ships with Windows.

To update: download the newer package, copy the same two files here, check the
signatures with `Get-AuthenticodeSignature`, and update this table.

## License (MIT)

Copyright (c) Microsoft Corporation. All rights reserved.

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
