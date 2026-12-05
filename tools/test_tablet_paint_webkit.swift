// macOS-only offline interaction check. No listener is created; HTTP is blocked
// by WebKit content rules and fetch is replaced with a transport-free session.
// swift tools/test_tablet_paint_webkit.swift <repository-root> <output-directory>
import Cocoa
import WebKit

let root = URL(fileURLWithPath: CommandLine.arguments[1])
let output = URL(fileURLWithPath: CommandLine.arguments[2])
try FileManager.default.createDirectory(at: output, withIntermediateDirectories: true)
let app = NSApplication.shared
app.setActivationPolicy(.regular)
let config = WKWebViewConfiguration()
config.websiteDataStore = .nonPersistent()
// Local module loading needs these test-only file-origin preferences.
config.preferences.setValue(true, forKey: "allowFileAccessFromFileURLs")
config.setValue(true, forKey: "allowUniversalAccessFromFileURLs")
let fixture = """
window.__errors=[];window.__submitted=null;
window.addEventListener('error',e=>window.__errors.push(e.message||'Resource failed'),true);
window.addEventListener('unhandledrejection',e=>window.__errors.push(String(e.reason)));
window.WebSocket=function(){throw Error('Network disabled')};window.EventSource=window.WebSocket;
window.fetch=async(path,options={})=>{
  path=new URL(String(path),location.href).pathname.split('/').pop();
  let data;
  if(path==='scene')data={version:1,object:1,name:'Offline painting review',colors:['#ef927e','#79a9b5','#f3e7cf'],parts:[{id:1,name:'Cube',base:1,vertices:[[-15,-15,-15],[15,-15,-15],[15,15,-15],[-15,15,-15],[-15,-15,15],[15,-15,15],[15,15,15],[-15,15,15]],faces:[[0,2,1],[0,3,2],[4,5,6],[4,6,7],[0,1,5],[0,5,4],[1,2,6],[1,6,5],[2,3,7],[2,7,6],[3,0,4],[3,4,7]],trees:Array(12).fill('0')}]};
  else if(path==='status')data={state:window.__submitted?'applied':'ready',message:'Applied in offline test'};
  else if(path==='apply'&&options.method==='POST'){window.__submitted=JSON.parse(options.body);data={state:'applying'};}
  else throw Error('Unexpected request: '+path);
  return {ok:true,json:async()=>data};
};
"""
config.userContentController.addUserScript(WKUserScript(source: fixture, injectionTime: .atDocumentStart, forMainFrameOnly: false))
class Delegate: NSObject, WKNavigationDelegate {
    func webView(_ webView: WKWebView, decidePolicyFor action: WKNavigationAction, decisionHandler: @escaping (WKNavigationActionPolicy)->Void) {
        decisionHandler(action.request.url?.isFileURL == true ? .allow : .cancel)
    }
}
let delegate = Delegate()
let reviewWidth = CommandLine.arguments.count > 3 ? Double(CommandLine.arguments[3])! : 1194
let reviewHeight = CommandLine.arguments.count > 4 ? Double(CommandLine.arguments[4])! : 834
let view = WKWebView(frame: NSRect(x:0,y:0,width:reviewWidth,height:reviewHeight),configuration:config)
view.navigationDelegate = delegate
let window = NSWindow(contentRect:view.frame,styleMask:[.titled,.closable],backing:.buffered,defer:false)
window.title="Porca tablet painting — offline review"
window.contentView=view
window.center();window.makeKeyAndOrderFront(nil);app.activate(ignoringOtherApps:true)
let target=root.appendingPathComponent("resources/web/tablet-paint/index.html")
WKContentRuleListStore.default().compileContentRuleList(forIdentifier:"PorcaOfflineOnly",encodedContentRuleList:"[{\"trigger\":{\"url-filter\":\"^https?://\"},\"action\":{\"type\":\"block\"}}]"){ rule,error in
    guard let rule=rule else {print(error as Any);exit(1)}
    config.userContentController.add(rule)
    view.loadFileURL(target,allowingReadAccessTo:target.deletingLastPathComponent())
}
DispatchQueue.main.asyncAfter(deadline:.now()+4){
    let script="""
    (()=>{
      const assert=(value,message)=>{if(!value)throw Error(message)};
      assert(document.querySelectorAll('.porca-filament').length===3,'Editor did not load');
      document.querySelectorAll('.porca-filament')[1].click();
      const cv=document.querySelector('.paint-canvas'),r=cv.getBoundingClientRect();
      cv.setPointerCapture=()=>{}; // Synthetic events have no system pointer capture.
      const event=type=>new PointerEvent(type,{pointerId:9,pointerType:'pen',clientX:r.left+r.width*.38,clientY:r.top+r.height*.50,pressure:.6,buttons:1,bubbles:true});
      cv.dispatchEvent(event('pointerdown'));cv.dispatchEvent(event('pointerup'));
      assert(!document.querySelector('button[title="Undo (⌘Z)"]').disabled,'Pencil did not paint');
      document.querySelector('button[title="Undo (⌘Z)"]').click();
      assert(!document.querySelector('button[title="Redo (⌘⇧Z)"]').disabled,'Undo did not preserve redo');
      document.querySelector('button[title="Redo (⌘⇧Z)"]').click();
      assert(!document.querySelector('button[title="Undo (⌘Z)"]').disabled,'Redo did not restore painting');
      assert(getComputedStyle(document.documentElement).getPropertyValue('--porca-primary').trim()==='#FF7B7B','Porca theme was lost');
      document.querySelectorAll('.porca-filament')[0].click();
      document.querySelector('button[aria-label^="Eyedropper"]').click();
      cv.dispatchEvent(event('pointerdown'));cv.dispatchEvent(event('pointerup'));
      assert(document.querySelectorAll('.porca-filament')[1].getAttribute('aria-pressed')==='true','Picker did not recover the painted filament');
      document.querySelector('button[aria-label^="Fill —"]').click();
      assert(document.querySelector('.tool-options'),'Fill options missing');
      document.querySelectorAll('.porca-filament')[2].click();
      cv.dispatchEvent(event('pointerdown'));cv.dispatchEvent(event('pointerup'));
      document.querySelector('button[aria-label^="Triangle —"]').click();
      document.querySelectorAll('.porca-filament')[0].click();
      cv.dispatchEvent(event('pointerdown'));cv.dispatchEvent(event('pointerup'));
      document.querySelector('button[title="Undo (⌘Z)"]').click();
      document.querySelector('button[aria-label^="Brush —"]').click();
      assert(document.querySelector('.tool-options'),'Brush options missing');
      assert(document.documentElement.scrollWidth<=innerWidth,'Editor overflows horizontally');
      document.querySelector('.porca-apply').click();
      return true;
    })();
    """
    view.evaluateJavaScript(script){ result,error in
        if let error=error {print(error);exit(1)}
        DispatchQueue.main.asyncAfter(deadline:.now()+1){
            let check="""
            (()=>{if(window.__errors.length)throw Error(window.__errors.join('; '));
            if(!window.__submitted?.parts[0].trees.some(tree=>tree!=='0'))throw Error('Apply omitted the painting');
            if(document.querySelector('.porca-apply').textContent.trim()!=='Applied')throw Error('Apply did not finish');
            return JSON.stringify(window.__submitted);})();
            """
            view.evaluateJavaScript(check){ value,error in
                guard let value=value as? String,error==nil else {print(error as Any);exit(1)}
                try! value.write(to:output.appendingPathComponent("webkit-paint.json"),atomically:true,encoding:.utf8)
                view.takeSnapshot(with:nil){ image,error in
                    guard let image=image,let data=image.tiffRepresentation,let bitmap=NSBitmapImageRep(data:data),let png=bitmap.representation(using:.png,properties:[:]) else {print(error as Any);exit(1)}
                    try! png.write(to:output.appendingPathComponent("webkit-editor.png"))
                    print("PASS: shipped WebKit editor paints, fills, picks colors, undoes, redoes and applies with Porca tokens through fake transport; no network requests.")
                    exit(0)
                }
            }
        }
    }
}
DispatchQueue.main.asyncAfter(deadline:.now()+30){print("FAIL: offline editor review timed out");exit(1)}
app.run()
