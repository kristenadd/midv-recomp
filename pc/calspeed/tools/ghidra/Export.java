import ghidra.app.script.GhidraScript;
import ghidra.app.decompiler.*;
import ghidra.app.cmd.function.DecompilerParameterIdCmd;
import ghidra.program.model.listing.*;
import ghidra.program.model.address.*;
import ghidra.program.model.data.*;
import ghidra.program.model.symbol.*;
import java.io.*;
import java.util.*;
public class Export extends GhidraScript {
  static final Set<String> EXTRA = new HashSet<>(Arrays.asList(("eer_gets eer_puts eer_incs eer_hstr eer_hstw eer_rank eer_geth eer_puth eer_bumph eer_tally_hist eer_start eer_play eer_stop eer_end "
    + "FUN_8007bd10 FUN_8007c2e8 FUN_8007c06c FUN_8007c158 FUN_8007cd60 default_values "
    + "cn_bong cn_check cn_init cn_discount cn_price cn_credits cn_continues cn_debit cn_dbcoin cn_chkcoin").split(" ")));
  void proto(String n, int k) throws Exception {
    for (Function f : currentProgram.getFunctionManager().getFunctions(true)) if (f.getName().equals(n)) {
      List<Parameter> l = new ArrayList<>(); for (int i=0;i<k;i++) l.add(new ParameterImpl("x"+i, FloatDataType.dataType, currentProgram));
      f.updateFunction("__stdcall", new ReturnParameterImpl(FloatDataType.dataType, currentProgram), l, Function.FunctionUpdateType.DYNAMIC_STORAGE_FORMAL_PARAMS, true, SourceType.USER_DEFINED);
      println("proto "+f.getSignature()+" "+Arrays.toString(f.getParameters())); }
  }
  public void run() throws Exception {
    String[] a = getScriptArgs();
    BufferedReader r = new BufferedReader(new FileReader(a[0])); String l; int n=0;
    while ((l=r.readLine())!=null) { String[] p=l.split(" "); long v=Long.parseLong(p[0],16); int t=Integer.parseInt(p[2]); int sz=Integer.parseInt(p[1],16);
      if (true) continue; if (t!=1||v<0x80000000L||p[4].equals("fff1")) continue; Address ad=toAddr(v);
      DataType d = sz==4?Undefined4DataType.dataType:sz==2?Undefined2DataType.dataType:null; if (d==null||v%sz!=0) continue;
      try { clearListing(ad, ad.add(sz-1)); createData(ad,d); n++; } catch (Exception e) { println(p[5]+": "+e.getMessage()); } }
    println("typed " + n);
    // MISSED: only reached through pointers
    for (String nn : "8001f74c 80061834 80069e14 8006ad1c".split(" ")) { Address ad=toAddr(Long.parseLong(nn,16)); if (getFunctionAt(ad)==null) { disassemble(ad); println("function "+createFunction(ad,null)); } }
    { Address at=toAddr(0x80042d50L); ArrayList<Address> to=new ArrayList<>(); for (long v : new long[]{0x80042d58L,0x80042e34L,0x80043218L,0x80043260L,0x80043408L,0x800434e4L,0x800434b4L}) { Address q=toAddr(v); disassemble(q); to.add(q); currentProgram.getReferenceManager().addMemoryReference(at,q,RefType.COMPUTED_JUMP,SourceType.USER_DEFINED,0); }
      Function f=getFunctionAt(toAddr(0x80042cfcL)); ghidra.app.cmd.function.CreateFunctionCmd.fixupFunctionBody(currentProgram,f,monitor);
      new ghidra.program.model.pcode.JumpTable(at,to,true,0).writeOverride(f); println("DoStars "+f.getBody().getNumAddresses()); }
    for (String nn : "sqrt sin cos tan acos asin atan exp log sinf cosf sqrtf asinf".split(" ")) proto(nn,1);
    for (String nn : "atan2 pow fmod atan2f".split(" ")) proto(nn,2);
    if (a.length>2) { DecompilerParameterIdCmd c = new DecompilerParameterIdCmd("pid", currentProgram.getMemory(), SourceType.ANALYSIS, true, true, 60); println("params "+c.applyTo(currentProgram, monitor)); }
    for (String nn : "GetSectorLength Length AbsDistance vec_magnitude pt_on_which_side_of_plane".split(" ")) for (Function f : currentProgram.getFunctionManager().getFunctions(true)) if (f.getName().equals(nn)) { f.setReturnType(FloatDataType.dataType, SourceType.USER_DEFINED); println("returns "+f.getSignature()+" "+f.getReturn().getVariableStorage()); }
    for (String nn : "ClearMalloc coldet_box coldet_boxorn coldet_car_vs_car coldet_car_vs_road_box create_tree".split(" ")) for (Function f : currentProgram.getFunctionManager().getFunctions(true)) if (f.getName().equals(nn)) { f.setReturnType(IntegerDataType.dataType, SourceType.USER_DEFINED); println("returns "+f.getSignature()+" "+f.getReturn().getVariableStorage()); }
    PrintWriter w = new PrintWriter(new FileWriter(a[1]));
    DecompInterface d = new DecompInterface(); DecompileOptions o = new DecompileOptions(); o.setMaxWidth(4000); d.setOptions(o); d.openProgram(currentProgram); n=0;
    for (Function f : currentProgram.getFunctionManager().getFunctions(true)) {
      if (f.getEntryPoint().getOffset()>=0x80076000L && !EXTRA.contains(f.getName())) continue;
      DecompileResults q = d.decompileFunction(f, 60, monitor);
      w.println("//==== " + f.getEntryPoint() + " " + f.getName() + " size " + f.getBody().getNumAddresses());
      StringBuilder sb = new StringBuilder("//ARGS"); for (Parameter z : q.getHighFunction()==null?f.getParameters():f.getParameters()) sb.append(" "+z.getVariableStorage());
      sb.append(" RET "+f.getReturn().getVariableStorage()); w.println(sb.toString());
      w.println(q.getDecompiledFunction()!=null ? q.getDecompiledFunction().getC() : "// FAILED "+q.getErrorMessage()); n++;
    }
    w.close(); println("functions " + n);
  }
}
