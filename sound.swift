// sound FILE: says "ready", reads "SECONDS", and lets the file be HEARD that much later.
// The output's own delay (Bluetooth earbuds have a large one) is taken off the wait.
import AVFoundation

let file = try AVAudioFile(forReading: URL(fileURLWithPath: CommandLine.arguments[1]))
let engine = AVAudioEngine(), node = AVAudioPlayerNode()
engine.attach(node)
engine.connect(node, to: engine.mainMixerNode, format: file.processingFormat)
try engine.start()  // early: waking the output takes time
node.scheduleFile(file, at: nil)
print("ready"); fflush(stdout)
guard let line = readLine(), let wait = Double(line) else { exit(0) }
let late = engine.outputNode.presentationLatency
let delay = max(0, wait - late)
let start = mach_absolute_time() + AVAudioTime.hostTime(forSeconds: delay)
node.play(at: AVAudioTime(hostTime: start))
Thread.sleep(forTimeInterval: delay + 3)
if let now = node.lastRenderTime, let at = node.playerTime(forNodeTime: now) {  // did it start on time?
    let due = AVAudioTime.seconds(forHostTime: now.hostTime) - AVAudioTime.seconds(forHostTime: start)
    let off = Double(at.sampleTime) / at.sampleRate - due
    FileHandle.standardError.write("sound: output delay \(Int(late * 1000)) ms, start error \(Int(off * 1000)) ms\n".data(using: .utf8)!)
}
Thread.sleep(forTimeInterval: max(0, Double(file.length) / file.processingFormat.sampleRate - 3) + 1)
