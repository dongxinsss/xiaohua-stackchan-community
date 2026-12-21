import AppKit
let paths = ["/Applications/Claude.app/Contents/Resources/electron.icns", "/Applications/ChatGPT.app/Contents/Resources/icon-codex-dark-color.png", "/Applications/Antigravity.app/Contents/Resources/icon.icns"]
print("#pragma once\n// Installed macOS app marks, prepacked for LVGL (RGB565 + A8).\nnamespace task_monitor {")
for side in [24,36] {
 print("alignas(4) inline constexpr unsigned char icons\(side)[3][\(side*side*3)] = {")
 for path in paths {
  let icon = NSImage(contentsOfFile:path)!
  let bitmap = NSBitmapImageRep(bitmapDataPlanes:nil,pixelsWide:side,pixelsHigh:side,bitsPerSample:8,samplesPerPixel:4,hasAlpha:true,isPlanar:false,colorSpaceName:.deviceRGB,bitmapFormat:[],bytesPerRow:side*4,bitsPerPixel:32)!
  NSGraphicsContext.saveGraphicsState()
  NSGraphicsContext.current = NSGraphicsContext(bitmapImageRep:bitmap)
  NSGraphicsContext.current!.imageInterpolation = .high
  icon.draw(in:NSRect(x:0,y:0,width:side,height:side),from:.zero,operation:.copy,fraction:1)
  NSGraphicsContext.restoreGraphicsState()
  var bytes=[Int](), alpha=[Int]()
  for i in 0..<(side*side) {
    let p=bitmap.bitmapData!+i*4
    if p[3] > 0 { for c in 0...2 {p[c]=UInt8(min(255,Int(p[c])*255/Int(p[3])))} }
    let rgb=(Int(p[0]>>3)<<11) | (Int(p[1]>>2)<<5) | Int(p[2]>>3)
    bytes.append(rgb&255);bytes.append(rgb>>8);alpha.append(Int(p[3]))
  }
  print("{")
  for (i,n) in (bytes+alpha).enumerated() {print(n,terminator:i%32==31 ? ",\n":",")}
  print("},")
 }
 print("};")
}
print("} // namespace task_monitor")
