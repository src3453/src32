`timescale 1ns/1ps
// Cycles from cmd_valid to done for the VPU state commands (words fed at 1/cycle).
module tb_vpu_state_timing;
    reg clk=0,rst_n=0,cmd_valid=0,data_valid=0;always #5 clk=~clk;
    reg [7:0] opcode=0;reg [23:0] length=0;reg [31:0] word=0;
    wire cmd_ready,data_ready,cfg_we,done,error;wire [10:0] cfg_addr;wire [31:0] cfg_data;
    vpu_state_commands dut(.clk,.rst_n,.cmd_valid,.cmd_ready,.cmd_opcode(opcode),.cmd_length(length),
        .data_valid,.data_ready,.data_word(word),.cfg_we,.cfg_ready(1'b1),.cfg_addr,.cfg_data,.done,.error);
    integer i,cycles,sent;
    task automatic run(input [7:0] op,input [23:0] len,input [31:0] w0,input [31:0] w1,input [31:0] rest);
        begin
            opcode=op;length=len;cmd_valid=1;cycles=0;sent=0;
            @(negedge clk);cmd_valid=0;cycles=1;
            while(!done)begin
                data_valid=sent<len;
                word=sent==0?w0:sent==1?w1:rest;
                if(data_valid && data_ready)sent=sent+1;
                @(negedge clk);cycles=cycles+1;if(cycles>1000)$fatal(1,"timeout");
            end
            data_valid=0;
            $display("STATE op=%0h len=%0d cycles=%0d error=%0d",op,len,cycles,error);
            @(negedge clk);
        end
    endtask
    initial begin
        repeat(3)@(negedge clk);rst_n=1;repeat(2)@(negedge clk);
        run(8'h01,2,0,1,0);
        run(8'h02,17,0,32'h3f800000,32'h3f800000);
        run(8'h15,17,0,1,32'h3f800000);
        $finish;
    end
endmodule
