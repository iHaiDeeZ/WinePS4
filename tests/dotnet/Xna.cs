// WinePS4's XNA 4 test: a small game made the way XNA 4 games are (XNA 4's API, 32-bit), which Wine Mono
// runs on FNA (FNA3D for the graphics, FAudio for the sound, SDL3 for the window and the controller). 300
// squares bounce over a colour that changes; Cross (A) plays a sound, Share (Back) or Escape ends it, and it
// ends by itself after 2 minutes. Logs FNA's own lines (its graphics driver), the frame rate every 5 s, the
// controller, and memory.
// It is built against Wine Mono's FNA itself (WineMono.FNA.dll: delay-signing XNA-named reference assemblies
// is refused on the PC that builds it), so it first loads XNA's assemblies by the names an XNA game's
// references carry (Microsoft.Xna.Framework*, 4.0.0.0, PublicKeyToken 842cf8be1de50553) and checks that their
// types are FNA's: the way Wine Mono binds a real XNA game.
// The same program under several names picks FNA3D's driver by its name (FNA3D_FORCE_DRIVER):
// xna.exe FNA3D's choice, xna-d3d11.exe Direct3D 11 (DXVK), xna-vulkan.exe SDL GPU on Vulkan,
// xna-opengl.exe OpenGL; xna64.exe is the 64-bit build.
using System;
using System.IO;
using System.Reflection;
using Microsoft.Xna.Framework;
using Microsoft.Xna.Framework.Audio;
using Microsoft.Xna.Framework.Graphics;
using Microsoft.Xna.Framework.Input;

class XnaTest : Game
{
    struct Box { public Vector2 Pos, Vel; public Color Color; public int Size; }

    readonly GraphicsDeviceManager graphics;
    SpriteBatch batch;
    Texture2D pixel, checker;
    SoundEffect beep;
    readonly Box[] boxes = new Box[300];
    readonly Random random = new Random(4);
    int frames, framesLogged;
    double elapsed, lastLog;
    bool padLogged, aWasDown;

    XnaTest()
    {
        graphics = new GraphicsDeviceManager(this);
        graphics.PreferredBackBufferWidth = 1280;
        graphics.PreferredBackBufferHeight = 720;
        graphics.SynchronizeWithVerticalRetrace = true;
        IsFixedTimeStep = false;
        IsMouseVisible = true;
        Window.Title = "XNA 4 test (" + (IntPtr.Size * 8) + "-bit)";
    }

    protected override void LoadContent()
    {
        TestLog.Line(string.Format("graphics device: {0}, back buffer {1}x{2}, profile {3}",
                                  GraphicsAdapter.DefaultAdapter.Description,
                                  GraphicsDevice.PresentationParameters.BackBufferWidth,
                                  GraphicsDevice.PresentationParameters.BackBufferHeight, GraphicsDevice.GraphicsProfile));
        batch = new SpriteBatch(GraphicsDevice);
        pixel = new Texture2D(GraphicsDevice, 1, 1);
        pixel.SetData(new[] { Color.White });
        checker = new Texture2D(GraphicsDevice, 64, 64);
        Color[] cells = new Color[64 * 64];
        for (int i = 0; i < cells.Length; i++)
            cells[i] = ((i % 64) / 8 + (i / 64) / 8) % 2 == 0 ? Color.White : new Color(255, 255, 255, 90);
        checker.SetData(cells);
        for (int i = 0; i < boxes.Length; i++)
        {
            boxes[i].Pos = new Vector2(random.Next(1200), random.Next(640));
            boxes[i].Vel = new Vector2(random.Next(-300, 300), random.Next(-300, 300));
            boxes[i].Color = new Color(random.Next(80, 256), random.Next(80, 256), random.Next(80, 256));
            boxes[i].Size = random.Next(12, 64);
        }
        try
        {
            // a 0.25 s tone, made here (no content files)
            byte[] pcm = new byte[44100 / 4 * 2];
            for (int i = 0; i < pcm.Length / 2; i++)
            {
                short s = (short)(Math.Sin(i * 2 * Math.PI * 660 / 44100) * 8000 * (1 - i / (double)(pcm.Length / 2)));
                pcm[2 * i] = (byte)s;
                pcm[2 * i + 1] = (byte)(s >> 8);
            }
            beep = new SoundEffect(pcm, 44100, AudioChannels.Mono);
            beep.Play();
            TestLog.Line("sound: played a tone (FAudio)");
        }
        catch (Exception e)
        {
            TestLog.Line("FAIL sound: " + e.GetType().Name + ": " + e.Message);
        }
        TestLog.Memory("content loaded");
    }

    protected override void Update(GameTime time)
    {
        GamePadState pad = GamePad.GetState(PlayerIndex.One);
        KeyboardState keys = Keyboard.GetState();
        if (pad.IsConnected && !padLogged)
        {
            TestLog.Line("controller: " + GamePad.GetCapabilities(PlayerIndex.One).GamePadType + " connected");
            padLogged = true;
        }
        if (pad.Buttons.Back == ButtonState.Pressed || keys.IsKeyDown(Keys.Escape))
        {
            TestLog.Line("Back or Escape: ending");
            Exit();
        }
        bool aDown = pad.Buttons.A == ButtonState.Pressed || keys.IsKeyDown(Keys.Space);
        if (aDown && !aWasDown && beep != null) { beep.Play(); TestLog.Line("A: tone"); }
        aWasDown = aDown;

        float dt = (float)time.ElapsedGameTime.TotalSeconds;
        elapsed += dt;
        int w = GraphicsDevice.Viewport.Width, h = GraphicsDevice.Viewport.Height;
        Vector2 push = pad.ThumbSticks.Left * new Vector2(400, -400);
        for (int i = 0; i < boxes.Length; i++)
        {
            Box b = boxes[i];
            b.Pos += (b.Vel + push) * dt;
            if (b.Pos.X < 0 || b.Pos.X + b.Size > w) { b.Vel.X = -b.Vel.X; b.Pos.X = MathHelper.Clamp(b.Pos.X, 0, w - b.Size); }
            if (b.Pos.Y < 0 || b.Pos.Y + b.Size > h) { b.Vel.Y = -b.Vel.Y; b.Pos.Y = MathHelper.Clamp(b.Pos.Y, 0, h - b.Size); }
            boxes[i] = b;
        }
        if (elapsed - lastLog >= 5)
        {
            TestLog.Line(string.Format("{0:F1} frames/s over the last {1:F0} s", (frames - framesLogged) / (elapsed - lastLog), elapsed - lastLog));
            framesLogged = frames;
            lastLog = elapsed;
        }
        if (elapsed > 120)
        {
            TestLog.Line("2 minutes: ending");
            Exit();
        }
        base.Update(time);
    }

    protected override void Draw(GameTime time)
    {
        float t = (float)elapsed;
        GraphicsDevice.Clear(new Color((float)(0.2 + 0.2 * Math.Sin(t)), (float)(0.15 + 0.15 * Math.Sin(t * 0.7 + 2)), (float)(0.35 + 0.2 * Math.Sin(t * 0.5 + 4))));
        batch.Begin(SpriteSortMode.Deferred, BlendState.AlphaBlend);
        batch.Draw(checker, new Rectangle(GraphicsDevice.Viewport.Width / 2 - 128, GraphicsDevice.Viewport.Height / 2 - 128, 256, 256), null,
                   Color.White * 0.6f, t, new Vector2(32, 32), SpriteEffects.None, 0);
        foreach (Box b in boxes)
            batch.Draw(pixel, new Rectangle((int)b.Pos.X, (int)b.Pos.Y, b.Size, b.Size), b.Color * 0.85f);
        batch.End();
        if (frames++ == 0) TestLog.Line("first frame drawn");
        base.Draw(time);
    }

    // FNA's log lines (which FNA3D driver it took, its errors) into ours: FNALoggerEXT, found by name, as
    // the program is built against XNA's own assemblies
    static void HookFnaLog()
    {
        Type logger = typeof(Game).Assembly.GetType("Microsoft.Xna.Framework.FNALoggerEXT");
        if (logger == null)
        {
            TestLog.Line("XNA from " + typeof(Game).Assembly.FullName + " (no FNA logger)");
            return;
        }
        TestLog.Line("XNA from " + typeof(Game).Assembly.GetName().Name + " (FNA)");
        foreach (string name in new[] { "LogInfo", "LogWarn", "LogError" })
        {
            string level = name.Substring(3).ToLowerInvariant();
            Action<string> log = s => TestLog.Line("FNA " + level + ": " + s);
            FieldInfo f = logger.GetField(name, BindingFlags.Public | BindingFlags.Static);
            if (f != null) f.SetValue(null, log);
        }
    }

    // XNA's assemblies by the full names a real XNA 4 game references, and a type of each: Wine Mono's GAC has
    // them as forwarders to its FNA, so each must come out as the very type this program uses
    static void CheckXnaBinding()
    {
        string[][] names = {
            new[] { "Microsoft.Xna.Framework", "Microsoft.Xna.Framework.Vector2" },
            new[] { "Microsoft.Xna.Framework.Game", "Microsoft.Xna.Framework.Game" },
            new[] { "Microsoft.Xna.Framework.Graphics", "Microsoft.Xna.Framework.Graphics.SpriteBatch" },
        };
        Type[] ours = { typeof(Vector2), typeof(Game), typeof(SpriteBatch) };
        for (int i = 0; i < names.Length; i++)
        {
            string full = names[i][0] + ", Version=4.0.0.0, Culture=neutral, PublicKeyToken=842cf8be1de50553";
            try
            {
                Assembly xna = Assembly.Load(full);
                Type t = xna.GetType(names[i][1], true);
                TestLog.Line((t == ours[i] ? "PASS" : "FAIL") + " XNA binding: " + names[i][0] + " 4.0.0.0 (" +
                             xna.Location + ") gives " + t.FullName + " from " + t.Assembly.GetName().Name);
            }
            catch (Exception e)
            {
                TestLog.Line("FAIL XNA binding: " + full + ": " + e.GetType().Name + ": " + e.Message);
            }
        }
    }

    static void Main()
    {
        TestLog.Start("xna");
        CheckXnaBinding();
        string exe = Path.GetFileNameWithoutExtension(Assembly.GetEntryAssembly().Location).ToLowerInvariant();
        foreach (string driver in new[] { "d3d11", "vulkan", "opengl" })
            if (exe.EndsWith("-" + driver))
            {
                Environment.SetEnvironmentVariable("FNA3D_FORCE_DRIVER", driver == "vulkan" ? "SDLGPU" : driver == "d3d11" ? "D3D11" : "OpenGL");
                if (driver == "vulkan") Environment.SetEnvironmentVariable("SDL_GPU_DRIVER", "vulkan");
                TestLog.Line("FNA3D_FORCE_DRIVER=" + Environment.GetEnvironmentVariable("FNA3D_FORCE_DRIVER"));
            }
        try
        {
            HookFnaLog();
            using (XnaTest game = new XnaTest())
                game.Run();
            TestLog.Line("game ended");
        }
        catch (Exception e)
        {
            TestLog.Line("FAIL: " + e);
        }
        TestLog.Memory("at end");
    }
}
