import ghidra.app.script.GhidraScript;
import ghidra.program.model.address.*;
import ghidra.program.model.listing.*;
import ghidra.program.model.symbol.*;
import java.io.*;
public class Names extends GhidraScript {
  public void run() throws Exception {
    BufferedReader r = new BufferedReader(new FileReader(getScriptArgs()[0])); String l; int n=0;
    while ((l=r.readLine())!=null) { String[] p=l.split(" "); long v=Long.parseLong(p[0],16); int t=Integer.parseInt(p[2]);
      if (t==4||t==3||v<0x80000000L||p[4].equals("fff1")) continue; Address a=toAddr(v);
      try { if (t==2) { disassemble(a); Function f=getFunctionAt(a); if (f==null) f=createFunction(a,p[5]); if (f!=null) f.setName(p[5],SourceType.IMPORTED); }
            else createLabel(a,p[5],true); n++; } catch (Exception e) { println(p[5]+": "+e.getMessage()); } }
    println("named " + n);
  }
}
