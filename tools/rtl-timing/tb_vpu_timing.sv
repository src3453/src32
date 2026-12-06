`timescale 1ns/1ps
// Cycle counter for the VPU RTL: vpu_geometry (T&L program) and
// vpu_shaded_raster (coverage + per-fragment interpolation, includes
// vpu_raster). pixel_ready is always high; texels ack after +tex_ack=N cycles.
module tb_vpu_timing;
    reg clk=0,rst_n=0,start=0,cfg_we=0;
    always #5 clk=~clk;
    reg [10:0] cfg_addr=0,read_addr=0;reg [31:0] cfg_data=0;
    wire [31:0] read_data;wire busy,done,error;wire [3:0] vertex_count;
    vpu_geometry geo(.clk,.rst_n,.start,.cfg_we,.cfg_addr,.cfg_data,.read_addr,.read_data,
        .busy,.done,.error,.vertex_count);
    reg [959:0] triangle=0;reg [1:0] mode=0;reg textured=0;reg [10:0] width=1,height=1;
    reg sstart=0;wire sbusy,sdone,serror,treq,pvalid;wire [19:0] taddr;
    wire [8:0] px;wire [7:0] py;wire [31:0] prgba,pdepth;
    reg tack=0;integer tex_lat=1,twait=0;
    vpu_shaded_raster shade(.clk,.rst_n,.start(sstart),.triangle,.shading_mode(mode),.textured,
        .width,.height,.busy(sbusy),.done(sdone),.error(serror),.tex_req(treq),.tex_addr(taddr),
        .tex_ack(tack),.tex_data(16'hf33f),.pixel_valid(pvalid),.pixel_ready(1'b1),
        .pixel_x(px),.pixel_y(py),.pixel_rgba(prgba),.pixel_depth(pdepth));
    always @(posedge clk)begin
        tack<=0;
        if(treq && !tack)begin if(twait>=tex_lat-1)begin tack<=1;twait<=0;end else twait<=twait+1;end
        else if(!treq)twait<=0;
    end
    integer pixels;
    always @(posedge clk) if(rst_n && pvalid) pixels<=pixels+1;
    reg [31:0] fixture[0:2047];reg [31:0] shade_cases[0:65535];
    string root;integer ngeo,nshade,c,n,cycles,fd;
    initial begin
        if(!$value$plusargs("out=%s",root) || !$value$plusargs("ngeo=%d",ngeo) || !$value$plusargs("nshade=%d",nshade))$fatal(1,"args");
        void'($value$plusargs("tex_ack=%d",tex_lat));
        $readmemh({root,"/shade_cases.hex"},shade_cases);
        repeat(3)@(negedge clk);rst_n=1;
        fd=$fopen({root,"/geo_cycles.txt"},"w");
        for(c=0;c<ngeo;c=c+1)begin
            $readmemh($sformatf("%s/geo_%0d.hex",root,c),fixture);
            for(n=0;n<2048;n=n+1)begin cfg_we=1;cfg_addr=n;cfg_data=fixture[n];@(negedge clk);end
            cfg_we=0;start=1;@(negedge clk);start=0;cycles=0;
            while(!done)begin @(negedge clk);cycles=cycles+1;if(cycles>2000000)$fatal(1,"geo timeout");end
            $fdisplay(fd,"%0d %0d %0d",cycles,vertex_count,error);
            @(negedge clk);
        end
        $fclose(fd);
        fd=$fopen({root,"/shade_cycles.txt"},"w");
        for(c=0;c<nshade;c=c+1)begin
            for(n=0;n<30;n=n+1)triangle[n*32+:32]=shade_cases[c*33+n];
            mode=shade_cases[c*33+30];textured=shade_cases[c*33+31];
            width=shade_cases[c*33+32][26:16];height=shade_cases[c*33+32][10:0];
            pixels=0;sstart=1;@(negedge clk);sstart=0;cycles=0;
            while(!sdone)begin @(negedge clk);cycles=cycles+1;if(cycles>40000000)$fatal(1,"shade timeout");end
            $fdisplay(fd,"%0d %0d %0d",cycles,pixels,serror);
            @(negedge clk);@(negedge clk);
        end
        $fclose(fd);$display("VPU timing done");$finish;
    end
endmodule
