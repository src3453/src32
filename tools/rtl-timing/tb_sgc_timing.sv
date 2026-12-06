`timescale 1ns/1ps
// Cycle counter for sgc_commands. Each case is a list of FIFO words preloaded
// with run=0; run is then raised and the cycles until the engine is idle again
// are counted. Memory acks after +ack=N cycles, pixel_ready is high except for
// +stall=P percent of the cycles. Output: one "cycles pixels" line per case.
module tb_sgc_timing;
    reg clk=0,rst_n=0,run=0,we=0;
    always #5 clk=~clk;
    reg [15:0] addr=0;reg [7:0] data=0;
    wire [7:0] rdata;
    wire enabled,busy,req,font,valid,cancel;
    wire [31:0] sat,count,rgba;
    wire [2:0] gp;
    wire [21:0] ma;
    wire [16:0] pa;
    reg ack=0;reg [7:0] md;
    reg [31:0] cases[0:262143];
    reg [31:0] rng=32'h2468ace1;
    integer ack_lat=1,stall=0,wait_n=0;
    wire ready=(rng[15:8]*100)>>8 >= stall;
    sgc_commands dut(.clk,.rst_n,.run,.mmio_we(we),.mmio_addr(addr),.mmio_wdata(data),.mmio_rdata(rdata),
        .enabled,.sat_base(sat),.sprite_count(count),.output_gp(gp),.render_errors(5'd0),.busy,
        .mem_req(req),.mem_font(font),.mem_cancel(cancel),.mem_addr(ma),.mem_ack(ack),.mem_data(md),
        .pixel_valid(valid),.pixel_ready(ready),.pixel_addr(pa),.pixel_rgba(rgba));
    // Memory model: ack_lat cycles after mem_req rises, one byte per transaction.
    always @(posedge clk)begin
        rng<={rng[30:0],rng[31]^rng[21]^rng[1]^rng[0]};
        ack<=0;
        if(req && !cancel && !ack)begin
            if(wait_n>=ack_lat-1)begin ack<=1;md<=font ? 8'hff : 8'h80;wait_n<=0;end
            else wait_n<=wait_n+1;
        end else if(!req) wait_n<=0;
    end
    integer pixels;
    always @(posedge clk) if(rst_n && valid && ready) pixels<=pixels+1;
    task automatic mmio(input [15:0] a,input [7:0] d);
        begin addr=a;data=d;we=1;@(negedge clk);we=0;end
    endtask
    string root;integer ncases,c,i,n,k,pos,cycles,fd;
    initial begin
        if(!$value$plusargs("out=%s",root))$fatal(1,"out");
        if(!$value$plusargs("ncases=%d",ncases))$fatal(1,"ncases");
        void'($value$plusargs("ack=%d",ack_lat));void'($value$plusargs("stall=%d",stall));
        $readmemh({root,"/sgc_cases.hex"},cases);
        fd=$fopen({root,"/sgc_cycles.txt"},"w");
        repeat(4)@(negedge clk);rst_n=1;
        mmio(7,1); // enable
        wait(!busy && dut.state==1);@(negedge clk);
        pos=0;
        for(c=0;c<ncases;c=c+1)begin
            n=cases[pos];pos=pos+1;
            run=0;
            for(i=0;i<n;i=i+1)begin
                for(k=0;k<4;k=k+1)mmio(16'h20+k,cases[pos+i]>>((3-k)*8));
            end
            pos=pos+n;
            repeat(4)@(negedge clk);
            pixels=0;cycles=0;run=1;
            @(negedge clk);
            while(busy)begin @(negedge clk);cycles=cycles+1;if(cycles>4000000)$fatal(1,"timeout case %0d",c);end
            run=0;
            $fdisplay(fd,"%0d %0d",cycles,pixels);
        end
        $fclose(fd);$display("SGC timing: %0d cases",ncases);$finish;
    end
endmodule
