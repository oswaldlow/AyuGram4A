// Local macOS asset export. Uses the installed Apple Color Emoji through CoreText.
// The font itself is never copied. Generated artwork retains Apple's rights.
import Foundation
import AppKit
import CoreText
let args = CommandLine.arguments
 guard args.count == 3 else { fatalError("usage: export_apple_emoji keys.json output-directory") }
let keys = try JSONDecoder().decode([[UInt32]].self, from: Data(contentsOf: URL(fileURLWithPath: args[1])))
let out = URL(fileURLWithPath: args[2], isDirectory: true)
try FileManager.default.createDirectory(at: out, withIntermediateDirectories: true)
let font = CTFontCreateWithName("AppleColorEmoji" as CFString, 192, nil)
var accepted = 0, skipped = [String]()
for key in keys {
    let name = key.map { String($0, radix:16) }.joined(separator:"-")
    if FileManager.default.fileExists(atPath:out.appendingPathComponent(name+".png").path) { accepted += 1; continue }
    var qualified = [UInt32]()
    for cp in key {
        qualified.append(cp)
        if cp < 0x10000 && cp != 0x200d && cp != 0x20e3 && cp != 0xfe0f { qualified.append(0xfe0f) }
    }
    var selected: CTLine? = nil
    for variant in [key,qualified] {
        let text = String(String.UnicodeScalarView(variant.compactMap(UnicodeScalar.init)))
        let candidate = CTLineCreateWithAttributedString(NSAttributedString(string:text,attributes:[.font:font]))
        let runs = CTLineGetGlyphRuns(candidate) as! [CTRun]
        guard runs.count == 1, CTRunGetGlyphCount(runs[0]) > 0,
              let actual = (CTRunGetAttributes(runs[0]) as NSDictionary)[kCTFontAttributeName],
              (CTFontCopyPostScriptName(actual as! CTFont) as String) == "AppleColorEmoji" else { continue }
        let count = CTRunGetGlyphCount(runs[0])
        var glyphs = Array<CGGlyph>(repeating:0,count:count)
        var advances = Array<CGSize>(repeating:.zero,count:count)
        CTRunGetGlyphs(runs[0],CFRange(location:0,length:0),&glyphs)
        CTRunGetAdvances(runs[0],CFRange(location:0,length:0),&advances)
        // Apple draws some couples as overlapping zero-advance colour layers.
        // Accept one occupied cell, but reject unsupported decomposed sequences.
        if !glyphs.contains(0) && advances.filter({$0.width > 0.5}).count == 1 {
            selected = candidate; break
        }
    }
    guard let line = selected else { skipped.append(name); continue }
    autoreleasepool {
        let color = CGColorSpaceCreateDeviceRGB()
        let context = CGContext(data:nil,width:320,height:320,bitsPerComponent:8,bytesPerRow:1280,space:color,bitmapInfo:CGImageAlphaInfo.premultipliedLast.rawValue)!
        context.textPosition = CGPoint(x:48,y:64)
        CTLineDraw(line,context)
        let bitmap = NSBitmapImageRep(cgImage:context.makeImage()!)
        let data = bitmap.representation(using:.png,properties:[:])!
        try! data.write(to:out.appendingPathComponent(name+".png"))
    }
    accepted += 1
}
let metadata: [String:Any] = ["font":CTFontCopyPostScriptName(font) as String,"version":CTFontCopyName(font,kCTFontVersionNameKey) as Any,"exported":accepted,"skipped":skipped]
let data = try JSONSerialization.data(withJSONObject:metadata,options:[.prettyPrinted,.sortedKeys])
try data.write(to:out.appendingPathComponent("export.json"))
print("Apple Color Emoji: \(accepted) single-glyph exports, \(skipped.count) unsupported keys keep the fallback")
